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
#include <queue>
#include <vector>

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
    // survive the translation unit. Pass 2 keeps calls by effect.
    struct FunctionCFG
    {
        explicit FunctionCFG(clang::FunctionDecl &function);
        const clang::Stmt *statement(const clang::CFGElement &element) const;
        std::unique_ptr<clang::CFG> cfg;
        llvm::SetVector<const clang::CFGBlock *> reachable;
        llvm::DenseMap<const clang::Expr *, FunctionId> calls;
        llvm::DenseMap<const clang::Expr *, FunctionId> loop_calls;

        llvm::DenseSet<const clang::Expr *> barrier_safepoints;

    private:
        llvm::DenseSet<const clang::Stmt *> unevaluated_;
        void exclude(const clang::Stmt *stmt);
    };
    // Start at the entry. A block's first incoming state must reach its
    // successors even when it contains no tracked slots.
    template <typename Facts, typename Transfer>
    void propagate(const FunctionCFG &flow, std::vector<Facts> &inputs,
                   const Transfer &transfer)
    {
        std::queue<const clang::CFGBlock *> pending;
        llvm::DenseSet<const clang::CFGBlock *> reached;
        auto *entry = &flow.cfg->getEntry();
        reached.insert(entry);
        pending.push(entry);
        while(!pending.empty())
        {
            auto *block = pending.front();
            pending.pop();
            Facts state = inputs[block->getBlockID()];
            transfer(*block, state);
            if(block->hasNoReturnElement())
                continue;
            for(const clang::CFGBlock *succ: block->succs())
            {
                if(!succ)
                    continue;
                auto &input = inputs[succ->getBlockID()];
                if(reached.insert(succ).second)
                    input = state;
                else if(!merge(input, state))
                    continue;
                pending.push(succ);
            }
        }
    }

}  // namespace cloverlint
#endif
