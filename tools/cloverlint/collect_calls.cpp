#include "collect_calls.h"
#include "call_graph.h"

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
#include <utility>

namespace cloverlint
{
    namespace
    {
        class CallGraphVisitor
            : public clang::RecursiveASTVisitor<CallGraphVisitor>
        {
            CallGraph &graph_;
            clang::SourceManager &sources_;
            clang::ASTNameGenerator names_;
            llvm::DenseMap<const clang::FunctionDecl *, FunctionId> ids_;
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

            FunctionId function(const clang::FunctionDecl *decl)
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
                    it->second = graph_.add_function(
                        std::move(key), decl->getQualifiedNameAsString());
                }
                return it->second;
            }

        public:
            CallGraphVisitor(CallGraph &graph, clang::ASTContext &context)
                : graph_(graph), sources_(context.getSourceManager()),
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
                    return RecursiveASTVisitor::TraverseDecl(decl);
                if(fn->isDependentContext() ||
                   !fn->doesThisDeclarationHaveABody() ||
                   sources_.isInSystemHeader(fn->getLocation()))
                    return true;
                llvm::SaveAndRestore saved(caller_);
                caller_ = function(fn);
                return RecursiveASTVisitor::TraverseDecl(fn);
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
                auto loc = sources_.getExpansionLoc(call->getExprLoc());
                graph_.add_call(
                    {*caller_,
                     function(callee),
                     {filename(loc), sources_.getSpellingLineNumber(loc),
                      sources_.getSpellingColumnNumber(loc)}});
                return true;
            }
        };

        struct Consumer : clang::ASTConsumer
        {
            explicit Consumer(CallGraph &graph) : graph(graph) {}
            void HandleTranslationUnit(clang::ASTContext &context) override
            {
                if(context.getDiagnostics().hasErrorOccurred())
                    return;
                CallGraphVisitor visitor(graph, context);
                visitor.TraverseDecl(context.getTranslationUnitDecl());
            }
            CallGraph &graph;
        };

        struct Factory
        {
            CallGraph &graph;
            std::unique_ptr<clang::ASTConsumer> newASTConsumer()
            {
                return std::make_unique<Consumer>(graph);
            }
        };
    }  // namespace

    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph)
    {
        Factory factory{graph};
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }
}  // namespace cloverlint
