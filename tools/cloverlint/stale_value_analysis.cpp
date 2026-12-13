#include "stale_value_analysis.h"

#include "clover_types.h"
#include "safepoint_analysis.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/DenseSet.h>

#include <optional>
#include <queue>
#include <string>
#include <vector>

namespace cloverlint
{
    namespace
    {
        using namespace clang;

        // A null witness means the local holds a valid snapshot. Absent
        // variables hold no snapshot on this path (e.g. a null pointer).
        struct State
        {
            llvm::DenseMap<const VarDecl *, const CallExpr *> locals;
            const CallExpr *stale_this = nullptr;
        };

        bool merge(State &input, const State &incoming)
        {
            bool changed = false;
            if(!input.stale_this && incoming.stale_this)
            {
                input.stale_this = incoming.stale_this;
                changed = true;
            }
            for(auto [var, cause]: incoming.locals)
            {
                auto [it, inserted] = input.locals.try_emplace(var, cause);
                if(inserted)
                    changed = true;
                else if(!it->second && cause)
                {
                    it->second = cause;
                    changed = true;
                }
            }
            return changed;
        }

        const DeclRefExpr *variable(const Expr *expr)
        {
            if(!expr)
                return nullptr;
            expr = expr->IgnoreParenImpCasts();
            if(auto *ctor = llvm::dyn_cast<CXXConstructExpr>(expr);
               ctor && ctor->getConstructor()->isCopyOrMoveConstructor())
                return variable(ctor->getArg(0));
            return llvm::dyn_cast<DeclRefExpr>(expr);
        }

        const VarDecl *local(const Expr *expr)
        {
            const auto *ref = variable(expr);
            return ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
        }

        // No origin means native storage. A present origin uses the same
        // witness as State::locals (nullptr while the address is fresh).
        using Origin = std::optional<const CallExpr *>;
        Origin pointee(const State &state, const Expr *expr);

        Origin storage(const State &state, const Expr *expr)
        {
            expr = expr->IgnoreParenImpCasts();
            if(!expr->isGLValue())
                return std::nullopt;
            if(auto *var = local(expr); var &&
                                        var->getType()->isReferenceType() &&
                                        state.locals.contains(var))
                return state.locals.lookup(var);
            if(auto *member = llvm::dyn_cast<MemberExpr>(expr))
            {
                auto *field =
                    llvm::dyn_cast<FieldDecl>(member->getMemberDecl());
                if(!field || field->getType()->isReferenceType())
                    return std::nullopt;
                return member->isArrow() ? pointee(state, member->getBase())
                                         : storage(state, member->getBase());
            }
            if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
               op && op->getOpcode() == UO_Deref)
                return pointee(state, op->getSubExpr());
            if(auto *sub = llvm::dyn_cast<ArraySubscriptExpr>(expr))
                return pointee(state, sub->getBase());
            if(auto *call = llvm::dyn_cast<CallExpr>(expr);
               call && returns_array_storage(call))
                return nullptr;
            return std::nullopt;
        }

        Origin pointee(const State &state, const Expr *expr)
        {
            expr = expr->IgnoreParenImpCasts();
            if(expr->getType()->isArrayType())
                return storage(state, expr);
            if(auto *var = local(expr); var &&
                                        var->getType()->isPointerType() &&
                                        state.locals.contains(var))
                return state.locals.lookup(var);
            if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
               op && op->getOpcode() == UO_AddrOf)
                return storage(state, op->getSubExpr());
            if(auto *op = llvm::dyn_cast<BinaryOperator>(expr);
               op && op->isAdditiveOp() && op->getType()->isPointerType())
                return pointee(state, op->getLHS()->getType()->isPointerType()
                                          ? op->getLHS()
                                          : op->getRHS());
            if(auto *call = llvm::dyn_cast<CallExpr>(expr);
               call && !call->isGLValue() && returns_array_storage(call))
                return nullptr;
            if(expr->getType()->isPointerType() && is_snapshot_expression(expr))
                return llvm::isa<CXXThisExpr>(expr) ? state.stale_this
                                                    : nullptr;
            return std::nullopt;
        }

        bool snapshot(const State &state, const Expr *expr)
        {
            if(is_snapshot_expression(expr))
                return true;
            if(expr->getType()->isPointerType() && pointee(state, expr))
                return true;
            return expr->isGLValue() && storage(state, expr).has_value();
        }

        void store_snapshot(State &state, const VarDecl *target,
                            const Expr *source)
        {
            if(!target || !target->hasLocalStorage())
                return;
            auto type = target->getType();
            if(classify(type) != ReferenceKind::Snapshot)
            {
                if(!type->isReferenceType() && !type->isPointerType())
                    return;
                if(!source)
                {
                    state.locals.erase(target);
                    return;
                }
                auto origin = type->isReferenceType() ? storage(state, source)
                                                      : pointee(state, source);
                if(origin)
                    state.locals[target] = *origin;
                else
                    state.locals.erase(target);
                return;
            }

            if(target->getType()->isPointerType() &&
               (!source || source->isNullPointerConstant(
                               target->getASTContext(),
                               Expr::NPC_ValueDependentIsNotNull)))
            {
                state.locals.erase(target);
                return;
            }

            if(source && llvm::isa<CXXThisExpr>(source->IgnoreParenImpCasts()))
                state.locals[target] = state.stale_this;
            else
                state.locals[target] = state.locals.lookup(local(source));
        }

        struct Assignment
        {
            const DeclRefExpr *target;
            const Expr *source;
        };

        std::optional<Assignment> assignment(const Stmt *stmt)
        {
            const Expr *target;
            const Expr *source;
            if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
               op && op->getOperator() == OO_Equal)
            {
                target = op->getArg(0);
                source = op->getArg(1);
            }
            else if(auto *binary = llvm::dyn_cast<BinaryOperator>(stmt);
                    binary && binary->getOpcode() == BO_Assign &&
                    binary->getLHS()->getType()->isPointerType())
            {
                target = binary->getLHS();
                source = binary->getRHS();
            }
            else
                return std::nullopt;

            // Writing through a reference uses its address, never rebinds it.
            auto *ref = variable(target);
            if(!ref || ref->getDecl()->getType()->isReferenceType())
                return std::nullopt;
            return Assignment{ref, source};
        }

        class FunctionCheck
        {
            const SafepointCalls &calls_;
            const CallGraph &graph_;
            const SafepointAnalysis &analysis_;
            DiagnosticsEngine &diagnostics_;
            llvm::DenseSet<const DeclRefExpr *> writes_;
            llvm::DenseSet<const CallExpr *> evaluated_;
            llvm::DenseSet<unsigned> reported_;

            bool managed_receiver_ = false;
            llvm::DenseMap<const CXXThisExpr *, const ValueDecl *> members_;

            void warn(const Expr *use, const CallExpr *cause,
                      const std::string &description)
            {
                auto location = use->getExprLoc();
                if(!reported_.insert(location.getRawEncoding()).second)
                    return;
                auto callee = calls_.at(cause);
                auto warning = diagnostics_.getCustomDiagID(
                    DiagnosticsEngine::Warning, "potentially stale %0");
                diagnostics_.Report(location, warning) << description;
                std::string chain = graph_.name(callee);
                for(const auto &edge: analysis_.explain(callee))
                    chain += " -> " + graph_.name(edge.callee);
                auto note = diagnostics_.getCustomDiagID(
                    DiagnosticsEngine::Note,
                    "call may reach a safepoint here via %0");
                diagnostics_.Report(cause->getExprLoc(), note) << chain;
            }

            const CallExpr *effect(const Stmt *stmt) const
            {
                if(!stmt)
                    return nullptr;
                if(auto *call = llvm::dyn_cast<CallExpr>(stmt);
                   call && evaluated_.contains(call))
                    return call;
                for(auto *child: stmt->children())
                    if(auto *cause = effect(child))
                        return cause;
                return nullptr;
            }

            // The CFG supplies one evaluation order. An ordinary argument can
            // also be evaluated before any sibling, even the one on its left.
            void check_arguments(const CallExpr *call, const State &state)
            {
                auto args = call->arguments();
                const Expr *receiver = nullptr;
                if(auto *member = llvm::dyn_cast<CXXMemberCallExpr>(call))
                    receiver = member->getImplicitObjectArgument();
                if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(call))
                {
                    // Other operator spellings have their own sequencing rules.
                    if(op->getOperator() != OO_Call)
                        return;
                    receiver = op->getArg(0);
                    args = llvm::make_range(args.begin() + 1, args.end());
                }

                // (*ptr).method(...) evaluates the same receiver as
                // ptr->method(...).
                if(receiver)
                {
                    auto *op = llvm::dyn_cast<UnaryOperator>(
                        receiver->IgnoreParenImpCasts());
                    if(op && op->getOpcode() == UO_Deref &&
                       snapshot(state, op->getSubExpr()))
                        receiver = op->getSubExpr();
                }

                for(auto *arg: args)
                {
                    auto *cause = effect(arg);
                    if(!cause)
                        continue;
                    if(receiver && snapshot(state, receiver))
                        warn(receiver, cause,
                             "receiver evaluated before a safepointing "
                             "argument");
                    for(auto *other: args)
                        if(other != arg && snapshot(state, other))
                            warn(other, cause,
                                 "argument that may be evaluated before a "
                                 "safepointing sibling");
                }
            }

            enum class Phase
            {
                Propagate,
                Diagnose
            };
            void transfer(const CFGBlock &block, State &state, Phase phase)
            {
                for(const auto &element: block)
                {
                    auto item = element.getAs<CFGStmt>();
                    if(!item)
                        continue;
                    auto *stmt = item->getStmt();
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                    {
                        for(auto *d: decl->decls())
                        {
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                                store_snapshot(state, var, var->getInit());
                        }
                    }
                    else if(auto *self = llvm::dyn_cast<CXXThisExpr>(stmt))
                    {
                        if(phase != Phase::Diagnose || !state.stale_this)
                            continue;
                        std::string description = "'this'";
                        if(auto *member = members_.lookup(self))
                        {
                            description +=
                                llvm::isa<CXXMethodDecl>(member)
                                    ? " implicitly calling method '"
                                    : " implicitly accessing member '";
                            description += member->getNameAsString() + "'";
                        }
                        warn(self, state.stale_this, description);
                    }
                    else if(auto *ref = llvm::dyn_cast<DeclRefExpr>(stmt))
                    {
                        if(phase == Phase::Diagnose && !writes_.contains(ref))
                        {
                            if(auto *cause = state.locals.lookup(local(ref)))
                            {
                                auto type = ref->getDecl()->getType();
                                std::string kind = "managed value '";
                                if(type->isReferenceType())
                                    kind = "interior reference '";
                                else if(type->isPointerType())
                                    kind = classify(type) ==
                                                   ReferenceKind::Snapshot
                                               ? "heap pointer '"
                                               : "interior pointer '";
                                warn(ref, cause,
                                     kind + ref->getDecl()->getNameAsString() +
                                         "'");
                            }
                        }
                    }
                    else if(auto *call = llvm::dyn_cast<CallExpr>(stmt))
                    {
                        if(phase == Phase::Diagnose)
                            check_arguments(call, state);
                        if(evaluated_.contains(call))
                        {
                            if(managed_receiver_ && !state.stale_this)
                                state.stale_this = call;
                            for(auto &entry: state.locals)
                                if(!entry.second)
                                    entry.second = call;
                        }
                    }
                    if(auto op = assignment(stmt))
                        store_snapshot(state, local(op->target), op->source);
                }
            }

        public:
            FunctionCheck(const SafepointCalls &calls, const CallGraph &graph,
                          const SafepointAnalysis &analysis,
                          DiagnosticsEngine &diagnostics)
                : calls_(calls), graph_(graph), analysis_(analysis),
                  diagnostics_(diagnostics)
            {
            }

            void run(const FunctionDecl &fn, const CFG &cfg)
            {
                if(auto *method = llvm::dyn_cast<CXXMethodDecl>(&fn))
                    managed_receiver_ = !method->isStatic() &&
                                        is_heap_object(method->getParent());

                // Only effects in reachable CFG elements count. For example,
                // creating a lambda does not evaluate its body.
                llvm::DenseSet<const CFGBlock *> reachable;
                std::vector<const CFGBlock *> blocks{&cfg.getEntry()};
                reachable.insert(blocks.front());
                for(size_t i = 0; i < blocks.size(); ++i)
                {
                    const CFGBlock *block = blocks[i];
                    for(const auto &element: *block)
                    {
                        if(auto item = element.getAs<CFGStmt>())
                        {
                            auto *stmt = item->getStmt();
                            if(auto *member = llvm::dyn_cast<MemberExpr>(stmt);
                               managed_receiver_ && member &&
                               member->isImplicitAccess())
                                if(auto *self = llvm::dyn_cast<CXXThisExpr>(
                                       member->getBase()
                                           ->IgnoreParenImpCasts()))
                                    members_[self] = member->getMemberDecl();
                            if(auto op = assignment(stmt))
                                writes_.insert(op->target);
                            if(auto *call = llvm::dyn_cast<CallExpr>(stmt);
                               call && calls_.contains(call))
                                evaluated_.insert(call);
                        }
                    }
                    for(const CFGBlock *succ: block->succs())
                        if(succ && reachable.insert(succ).second)
                            blocks.push_back(succ);
                }
                if(evaluated_.empty())
                    return;

                std::vector<State> inputs(cfg.getNumBlockIDs());
                auto &entry = inputs[cfg.getEntry().getBlockID()];
                for(auto *param: fn.parameters())
                {
                    auto type = param->getType();
                    if(classify(type) == ReferenceKind::Snapshot ||
                       (type->isReferenceType() &&
                        is_heap_object(
                            type->getPointeeType()->getAsCXXRecordDecl())))
                        entry.locals[param] = nullptr;
                }

                std::queue<const CFGBlock *> pending;
                for(auto *block: blocks)
                    pending.push(block);
                while(!pending.empty())
                {
                    auto *block = pending.front();
                    pending.pop();
                    State state = inputs[block->getBlockID()];
                    transfer(*block, state, Phase::Propagate);
                    for(const CFGBlock *succ: block->succs())
                        if(succ && merge(inputs[succ->getBlockID()], state))
                            pending.push(succ);
                }
                for(auto *block: blocks)
                    transfer(*block, inputs[block->getBlockID()],
                             Phase::Diagnose);
            }
        };
    }  // namespace

    void check_function(clang::FunctionDecl &function,
                        const SafepointCalls &calls, const CallGraph &graph,
                        const SafepointAnalysis &analysis)
    {
        auto &context = function.getASTContext();
        clang::CFG::BuildOptions options;
        options.setAllAlwaysAdd();
        auto cfg = clang::CFG::buildCFG(&function, function.getBody(), &context,
                                        options);
        if(cfg)
            FunctionCheck(calls, graph, analysis, context.getDiagnostics())
                .run(function, *cfg);
    }
}  // namespace cloverlint
