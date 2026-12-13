#ifndef CL_CLOVERLINT_FUNCTION_CFG_H
#define CL_CLOVERLINT_FUNCTION_CFG_H

#include "call_graph.h"

#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SetVector.h>
#include <memory>
#include <optional>

namespace cloverlint
{
    struct CallSite
    {
        const clang::Expr *expr;
        const clang::FunctionDecl *callee;
        llvm::ArrayRef<const clang::Expr *> args;
    };

    inline std::optional<CallSite> call_site(const clang::Stmt *stmt)
    {
        if(auto *call = llvm::dyn_cast<clang::CallExpr>(stmt))
            return CallSite{call,
                            call->getDirectCallee(),
                            {call->getArgs(), call->getNumArgs()}};
        if(auto *ctor = llvm::dyn_cast<clang::CXXConstructExpr>(stmt))
            return CallSite{ctor,
                            ctor->getConstructor(),
                            {ctor->getArgs(), ctor->getNumArgs()}};
        return std::nullopt;
    }

    // Owned for one function in one pass. Only stable IDs and locations
    // survive the translation unit. Pass 2 retains just safepointing calls.
    struct FunctionCFG
    {
        explicit FunctionCFG(clang::FunctionDecl &function);
        const clang::Stmt *statement(const clang::CFGElement &element) const;
        std::unique_ptr<clang::CFG> cfg;
        llvm::SetVector<const clang::CFGBlock *> reachable;
        llvm::DenseMap<const clang::Expr *, FunctionId> calls;
        // Writes can transfer an existing witness without being a safepoint.
        llvm::DenseMap<const clang::Expr *, FunctionId> writers;

    private:
        llvm::DenseSet<const clang::Stmt *> unevaluated_;
        void exclude(const clang::Stmt *stmt);
    };
}  // namespace cloverlint
#endif
