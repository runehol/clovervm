#include "function_cfg.h"
#include <clang/AST/ExprConcepts.h>

namespace cloverlint
{
    FunctionCFG::FunctionCFG(clang::FunctionDecl &function)
    {
        clang::CFG::BuildOptions options;
        options.setAllAlwaysAdd();
        options.AddInitializers = true;
        options.AddCXXDefaultInitExprInCtors = true;
        options.AddCXXDefaultInitExprInAggregates = true;
        cfg = clang::CFG::buildCFG(&function, function.getBody(),
                                   &function.getASTContext(), options);
        if(!cfg)
            return;
        reachable.insert(&cfg->getEntry());
        for(size_t i = 0; i < reachable.size(); ++i)
        {
            const auto *block = reachable[i];
            // Clang can emit CFG elements even for unevaluated operands
            // (notably noexcept). Exclude the entire operand, including reads
            // and writes, before either pass consumes these blocks.
            for(const auto &element: *block)
            {
                auto item = element.getAs<clang::CFGStmt>();
                if(!item)
                    continue;
                auto *stmt = item->getStmt();
                auto *typeid_expr = llvm::dyn_cast<clang::CXXTypeidExpr>(stmt);
                auto *call = llvm::dyn_cast<clang::CallExpr>(stmt);
                if(llvm::isa<clang::CXXNoexceptExpr, clang::RequiresExpr,
                             clang::UnaryExprOrTypeTraitExpr>(stmt) ||
                   (typeid_expr && !typeid_expr->isPotentiallyEvaluated()) ||
                   (call &&
                    call->isUnevaluatedBuiltinCall(function.getASTContext())))
                    exclude(stmt);
            }
            for(const clang::CFGBlock *succ: block->succs())
                if(succ)
                    reachable.insert(succ);
        }
    }

    void FunctionCFG::exclude(const clang::Stmt *stmt)
    {
        if(stmt && unevaluated_.insert(stmt).second)
            for(auto *child: stmt->children())
                exclude(child);
    }

    const clang::Stmt *
    FunctionCFG::statement(const clang::CFGElement &element) const
    {
        auto item = element.getAs<clang::CFGStmt>();
        if(!item || unevaluated_.contains(item->getStmt()))
            return nullptr;
        return item->getStmt();
    }
}  // namespace cloverlint
