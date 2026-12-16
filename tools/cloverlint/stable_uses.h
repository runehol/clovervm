#ifndef CL_CLOVERLINT_STABLE_USES_H
#define CL_CLOVERLINT_STABLE_USES_H

#include "clover_types.h"
#include <clang-tidy/utils/DeclRefExprUtils.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/Analysis/Analyses/ExprMutationAnalyzer.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>

namespace cloverlint::detail
{
    using namespace clang;
    // Check only candidates with a stable source, once per function.
    class StableUses
    {
        const FunctionDecl &fn;
        llvm::DenseSet<const Expr *> handled;
        llvm::DenseMap<const VarDecl *, bool> cache;

        // Check the child position, since a condition may consume the
        // assignment result and a case label may also contain expressions.
        static bool is_statement_position(const Stmt *parent, const Stmt *stmt)
        {
            if(auto *branch = llvm::dyn_cast<IfStmt>(parent))
                return branch->getThen() == stmt || branch->getElse() == stmt;
            if(auto *loop = llvm::dyn_cast<ForStmt>(parent))
                return loop->getBody() == stmt || loop->getInc() == stmt ||
                       loop->getInit() == stmt;
            if(auto *loop = llvm::dyn_cast<CXXForRangeStmt>(parent))
                return loop->getBody() == stmt;
            if(auto *loop = llvm::dyn_cast<WhileStmt>(parent))
                return loop->getBody() == stmt;
            if(auto *loop = llvm::dyn_cast<DoStmt>(parent))
                return loop->getBody() == stmt;
            if(auto *label = llvm::dyn_cast<SwitchCase>(parent))
                return label->getSubStmt() == stmt;
            return llvm::isa<CompoundStmt, LabelStmt>(parent);
        }

        bool read_only(const VarDecl &var) const
        {
            namespace refs = clang::tidy::utils::decl_ref_expr;
            auto &ctx = fn.getASTContext();
            auto &body = *fn.getBody();
            auto reads = refs::constReferenceDeclRefExprs(var, body, ctx, 0);
            for(auto *ref: refs::allDeclRefExprs(var, body, ctx))
            {
                if(reads.contains(ref) || handled.contains(ref) ||
                   ExprMutationAnalyzer::isUnevaluated(ref, ctx))
                    continue;
                // A braced initializer can have both a syntactic and a
                // semantic parent. A by-value copy still only reads it.
                if(refs::isCopyConstructorArgument(*ref, fn, ctx))
                    continue;
                auto parents = ctx.getParents(*ref);
                if(parents.size() != 1)
                    return false;
                // Ordinary captures use the same declaration in the
                // body. An init-capture introduces a separate binding.
                if(parents[0].get<LambdaExpr>())
                    continue;
                auto *alias = parents[0].get<VarDecl>();
                if(!alias || !alias->isInitCapture())
                    return false;
                auto owners = ctx.getParents(*alias);
                auto *lambda =
                    owners.size() == 1 ? owners[0].get<LambdaExpr>() : nullptr;
                if(!lambda ||
                   !refs::isOnlyUsedAsConst(*alias, *lambda->getBody(), ctx, 0))
                    return false;
            }
            return true;
        }

    public:
        explicit StableUses(const FunctionDecl &fn) : fn(fn) {}

        bool allows(const VarDecl *var)
        {
            auto [it, inserted] = cache.try_emplace(var, false);
            if(inserted)
                it->second = read_only(*var);
            return it->second;
        }

        // Clang reuses the outer declaration for references to the
        // closure's private copy. Its initializer still runs outside.
        void record_copies(const LambdaExpr &lambda)
        {
            namespace refs = clang::tidy::utils::decl_ref_expr;
            for(const auto &capture: lambda.captures())
            {
                if(capture.getCaptureKind() != LCK_ByCopy ||
                   !capture.capturesVariable())
                    continue;
                auto *var = llvm::dyn_cast<VarDecl>(capture.getCapturedVar());
                if(!var || var->isInitCapture() ||
                   classify(var->getType()) != ReferenceKind::Snapshot)
                    continue;
                for(auto *ref: refs::allDeclRefExprs(*var, *lambda.getBody(),
                                                     fn.getASTContext()))
                    handled.insert(ref);
            }
        }

        void record_binding(const VarDecl *var)
        {
            auto type = var->getType();
            if(type->isReferenceType() &&
               type->getPointeeType().isConstQualified() && var->hasInit())
            {
                // Follow the binding itself, without exempting any side
                // effects that precede it in the initializer.
                auto *bound = var->getInit()
                                  ->IgnoreParenImpCasts()
                                  ->skipRValueSubobjectAdjustments();
                handled.insert(bound->IgnoreParenImpCasts());
            }
        }

        void record_assignment(const Stmt *stmt, const Expr *target)
        {
            auto *ref = llvm::dyn_cast<DeclRefExpr>(target);
            if(!ref)
                return;
            auto &ctx = ref->getDecl()->getASTContext();
            auto parents = ctx.getParents(*stmt);
            if(parents.size() == 1)
                if(auto *cleanup = parents[0].get<ExprWithCleanups>())
                {
                    stmt = cleanup;
                    parents = ctx.getParents(*cleanup);
                }
            if(parents.size() != 1)
                return;
            auto *outer = parents[0].get<Stmt>();
            if(outer && is_statement_position(outer, stmt))
                handled.insert(ref);
        }
    };

}  // namespace cloverlint::detail
#endif
