#include "collect_calls.h"
#include "call_graph.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"
#include "stale_value_analysis.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/DenseMap.h>

#include <llvm/Support/raw_ostream.h>

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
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

            std::optional<FunctionId> function(const std::string &key,
                                               const clang::FunctionDecl *)
            {
                return graph.find_function(key);
            }
        };

        using InventoryRow =
            std::tuple<std::string, unsigned, unsigned, std::string,
                       std::string, std::string, std::string>;

        struct Inventory
        {
            std::set<InventoryRow> &rows;
            clang::QualType dispatch_type;

            void record(SourceLocation loc, const clang::FunctionDecl *caller,
                        const clang::CallExpr *call,
                        const clang::FunctionDecl *method)
            {
                using namespace clang;
                auto *callee = call->getCallee()->IgnoreParenImpCasts();
                // Unresolved expressions in template constraints have no
                // runtime target, even inside an instantiated declaration.
                if(callee->isTypeDependent())
                    return;
                auto type = method ? method->getType() : callee->getType();
                auto *member = llvm::dyn_cast<MemberExpr>(callee);
                if(loc.file.ends_with("/src/runtime/interpreter.cpp"))
                {
                    if(!dispatch_type.isNull() &&
                       type.getCanonicalType() == dispatch_type)
                        return;
                    if(member)
                    {
                        auto name =
                            member->getMemberDecl()->getQualifiedNameAsString();
                        if(name.starts_with("cl::TrustedHandler::") ||
                           name.starts_with("cl::NativeFunctionTarget::"))
                            return;
                    }
                }

                std::string kind = "expression";
                std::string target;
                if(method)
                {
                    kind = "virtual";
                    target = method->getQualifiedNameAsString();
                }
                else if(member)
                {
                    kind = "field";
                    target =
                        member->getMemberDecl()->getQualifiedNameAsString();
                }
                else if(auto *op = llvm::dyn_cast<BinaryOperator>(callee);
                        op && op->isPtrMemOp())
                {
                    kind = "member-pointer";
                    auto *pointer = op->getRHS()->IgnoreParenImpCasts();
                    type = pointer->getType();
                    llvm::raw_string_ostream out(target);
                    pointer->printPretty(
                        out, nullptr,
                        caller->getASTContext().getPrintingPolicy());
                }
                else if(auto *ref = llvm::dyn_cast<DeclRefExpr>(callee))
                {
                    kind = llvm::isa<ParmVarDecl>(ref->getDecl()) ? "parameter"
                                                                  : "variable";
                    target = ref->getDecl()->getNameAsString();
                }
                else
                {
                    if(llvm::isa<ArraySubscriptExpr>(callee))
                        kind = "table";
                    llvm::raw_string_ostream out(target);
                    callee->printPretty(
                        out, nullptr,
                        caller->getASTContext().getPrintingPolicy());
                }
                rows.emplace(loc.file, loc.line, loc.column,
                             caller->getQualifiedNameAsString(), kind, target,
                             type.getCanonicalType().getAsString());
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
                if constexpr(std::is_same_v<Pass, Inventory>)
                    if(auto *alias =
                           llvm::dyn_cast_or_null<clang::TypedefNameDecl>(decl);
                       alias && alias->getName() == "DispatchTableEntry" &&
                       alias->getQualifiedNameAsString() ==
                           "cl::DispatchTableEntry")
                        pass_.dispatch_type =
                            alias->getUnderlyingType().getCanonicalType();
                auto *fn = llvm::dyn_cast_or_null<clang::FunctionDecl>(decl);
                if(!fn)
                    return Base::TraverseDecl(decl);
                if(fn->isDependentContext() ||
                   !fn->doesThisDeclarationHaveABody() ||
                   sources_.isInSystemHeader(fn->getLocation()))
                    return true;
                if constexpr(std::is_same_v<Pass, Inventory>)
                    process(*fn, std::nullopt);
                else
                {
                    auto id = function(fn);
                    if constexpr(std::is_same_v<Pass, Collect>)
                        process(*fn, id);
                    else if(id && pass_.analysis.may_safepoint(*id))
                        process(*fn, id);
                }
                // Still visit nested declarations, including lambda call
                // operators.
                return Base::TraverseDecl(fn);
            }

            void process(clang::FunctionDecl &fn,
                         std::optional<FunctionId> caller)
            {
                FunctionCFG flow(fn);
                if(!flow.cfg)
                {
                    auto &diagnostics = fn.getASTContext().getDiagnostics();
                    auto id = diagnostics.getCustomDiagID(
                        clang::DiagnosticsEngine::Error,
                        "CloverLint could not build control flow for %0");
                    diagnostics.Report(fn.getLocation(), id) << &fn;
                    return;
                }
                for(auto *block: flow.reachable)
                    for(const auto &element: *block)
                        if(auto *stmt = flow.statement(element))
                            if(auto site = call_site(stmt))
                                record(fn, caller, flow, *site);

                if constexpr(std::is_same_v<Pass, Collect>)
                    collect_reference_requirements(fn, *caller, flow,
                                                   pass_.graph);
                else if constexpr(std::is_same_v<Pass, Check>)
                    if(!flow.calls.empty())
                        check_function(fn, flow, pass_.graph, pass_.analysis);
            }

            void record(const clang::FunctionDecl &fn,
                        std::optional<FunctionId> caller, FunctionCFG &flow,
                        CallSite site)
            {
                const auto *callee = site.callee;
                if(callee && callee->isDependentContext())
                    return;
                auto *call = llvm::dyn_cast<clang::CallExpr>(site.expr);
                auto *method =
                    llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                bool indirect = !callee;
                if(call && method && method->isVirtual())
                {
                    auto *member = llvm::dyn_cast<clang::MemberExpr>(
                        call->getCallee()->IgnoreParenImpCasts());
                    indirect = !member || !member->hasQualifier();
                }
                auto location = [&] {
                    auto loc =
                        sources_.getExpansionLoc(site.expr->getExprLoc());
                    return SourceLocation{
                        filename(loc), sources_.getSpellingLineNumber(loc),
                        sources_.getSpellingColumnNumber(loc)};
                };
                if constexpr(std::is_same_v<Pass, Inventory>)
                {
                    if(indirect && call)
                        pass_.record(location(), &fn, call, method);
                }
                else
                {
                    // The arguments of a noreturn call still have CFG elements.
                    if(indirect || callee->isNoReturn())
                        return;
                    auto id = function(callee);
                    if(!id)
                        return;
                    if constexpr(std::is_same_v<Pass, Check>)
                        if(!pass_.analysis.may_safepoint(*id))
                            return;
                    if(flow.calls.try_emplace(site.expr, *id).second)
                    {
                        if constexpr(std::is_same_v<Pass, Collect>)
                            pass_.graph.add_call({*caller, *id, location()});
                    }
                }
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

    int inventory_indirect_calls(clang::tooling::ClangTool &tool)
    {
        std::set<InventoryRow> rows;
        Factory factory{Inventory{rows, {}}};
        int status =
            tool.run(clang::tooling::newFrontendActionFactory(&factory).get());
        if(status)
            llvm::errs() << "clover-lint: incomplete indirect call inventory\n";
        for(const auto &[file, line, column, caller, kind, target, signature]:
            rows)
            llvm::outs() << file << ':' << line << ':' << column << '\t'
                         << caller << '\t' << kind << '\t' << target << '\t'
                         << signature << '\n';
        return status;
    }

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
        Factory factory{Check{graph, analysis}};
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }
}  // namespace cloverlint
