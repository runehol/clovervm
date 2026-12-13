#include "collect_calls.h"
#include "call_graph.h"
#include "safepoint_analysis.h"
#include "stale_value_analysis.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/Support/SaveAndRestore.h>

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace cloverlint
{
    namespace
    {
        struct Collect
        {
            CallGraph &graph;
            std::optional<FunctionId> function(std::string key,
                                               const clang::FunctionDecl *decl)
            {
                return graph.add_function(std::move(key),
                                          decl->getQualifiedNameAsString());
            }
        };

        struct Check
        {
            const CallGraph &graph;
            const SafepointAnalysis &analysis;
            SafepointCalls calls;

            std::optional<FunctionId> function(const std::string &key,
                                               const clang::FunctionDecl *)
            {
                return graph.find_function(key);
            }
        };

        template <class Pass>
        class CallGraphVisitor
            : public clang::RecursiveASTVisitor<CallGraphVisitor<Pass>>
        {
            using Base = clang::RecursiveASTVisitor<CallGraphVisitor<Pass>>;
            Pass &pass_;
            clang::SourceManager &sources_;
            clang::ASTNameGenerator names_;
            llvm::DenseMap<const clang::FunctionDecl *,
                           std::optional<FunctionId>>
                ids_;
            std::optional<FunctionId> caller_;

            // A compile command may spell its input relative to its own
            // working directory. Match diagnostics against the actual file.
            std::string filename(clang::SourceLocation loc) const
            {
                if(auto file =
                       sources_.getFileEntryRefForID(sources_.getFileID(loc)))
                {
                    auto path = file->getFileEntry().tryGetRealPathName();
                    if(!path.empty())
                        return path.str();
                }
                return sources_.getFilename(loc).str();
            }

            std::optional<FunctionId> function(const clang::FunctionDecl *decl)
            {
                decl = decl->getCanonicalDecl();
                auto [it, inserted] = ids_.try_emplace(decl);
                if(inserted)
                {
                    std::string key = names_.getName(decl);
                    if(!decl->isExternallyVisible())
                    {
                        auto start = sources_.getLocForStartOfFile(
                            sources_.getMainFileID());
                        key = filename(start) + ":" + key;
                    }
                    it->second = pass_.function(std::move(key), decl);
                }
                return it->second;
            }

        public:
            CallGraphVisitor(Pass &pass, clang::ASTContext &context)
                : pass_(pass), sources_(context.getSourceManager()),
                  names_(context)
            {
            }

            bool shouldVisitTemplateInstantiations() const { return true; }
            // Attribute lambda bodies to their call operators, not the
            // enclosing function that creates the closure.
            bool shouldVisitImplicitCode() const { return true; }

            bool TraverseDecl(clang::Decl *decl)
            {
                auto *fn = llvm::dyn_cast_or_null<clang::FunctionDecl>(decl);
                if(!fn)
                    return Base::TraverseDecl(decl);
                if(fn->isDependentContext() ||
                   !fn->doesThisDeclarationHaveABody() ||
                   sources_.isInSystemHeader(fn->getLocation()))
                    return true;
                llvm::SaveAndRestore saved(caller_);
                caller_ = function(fn);
                if(!Base::TraverseDecl(fn))
                    return false;
                if constexpr(std::is_same_v<Pass, Check>)
                {
                    if(caller_ && pass_.analysis.may_safepoint(*caller_))
                        check_function(*fn, pass_.calls, pass_.graph,
                                       pass_.analysis);
                }
                return true;
            }

            bool VisitCallExpr(clang::CallExpr *call)
            {
                if(!caller_)
                    return true;
                const auto *callee = call->getDirectCallee();
                if(!callee || callee->isDependentContext())
                    return true;
                if(const auto *method =
                       llvm::dyn_cast<clang::CXXMethodDecl>(callee);
                   method && method->isVirtual())
                {
                    auto *member = llvm::dyn_cast<clang::MemberExpr>(
                        call->getCallee()->IgnoreParenImpCasts());
                    if(!member || !member->hasQualifier())
                        return true;
                }
                auto id = function(callee);
                if(!id)
                    return true;
                if constexpr(std::is_same_v<Pass, Check>)
                {
                    if(pass_.analysis.may_safepoint(*id))
                        pass_.calls.try_emplace(call, *id);
                }
                else
                {
                    auto loc = sources_.getExpansionLoc(call->getExprLoc());
                    pass_.graph.add_call(
                        {*caller_,
                         *id,
                         {filename(loc), sources_.getSpellingLineNumber(loc),
                          sources_.getSpellingColumnNumber(loc)}});
                }
                return true;
            }
        };

        template <class Pass> struct Consumer : clang::ASTConsumer
        {
            explicit Consumer(Pass pass) : pass(std::move(pass)) {}
            void HandleTranslationUnit(clang::ASTContext &context) override
            {
                if(context.getDiagnostics().hasErrorOccurred())
                    return;
                CallGraphVisitor<Pass> visitor(pass, context);
                visitor.TraverseDecl(context.getTranslationUnitDecl());
            }
            Pass pass;
        };

        template <class Pass> struct Factory
        {
            Pass pass;
            std::unique_ptr<clang::ASTConsumer> newASTConsumer()
            {
                return std::make_unique<Consumer<Pass>>(pass);
            }
        };
    }  // namespace

    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph)
    {
        Factory factory{Collect{graph}};
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }

    int check_stale_values(clang::tooling::ClangTool &tool,
                           const CallGraph &graph,
                           const SafepointAnalysis &analysis)
    {
        Factory factory{Check{graph, analysis, SafepointCalls{}}};
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }
}  // namespace cloverlint
