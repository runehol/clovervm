#include "stale_value_analysis.h"

#include "clover_types.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTLambda.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/DenseSet.h>

#include <optional>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace cloverlint
{
    namespace
    {
        using namespace clang;

        using FieldSlot = std::pair<const VarDecl *, const FieldDecl *>;

        // A null witness means the local holds a valid snapshot. Absent
        // variables hold no snapshot on this path (e.g. a null pointer).
        struct State
        {
            llvm::DenseMap<const VarDecl *, const Expr *> locals;
            llvm::DenseMap<FieldSlot, const Expr *> fields;
            const Expr *stale_this = nullptr;
        };

        template <typename Map>
        bool merge_slots(Map &input, const Map &incoming)
        {
            bool changed = false;
            for(auto [var, cause]: incoming)
            {
                auto [it, inserted] = input.try_emplace(var, cause);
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

        bool merge(State &input, const State &incoming)
        {
            bool changed = merge_slots(input.locals, incoming.locals);
            changed |= merge_slots(input.fields, incoming.fields);
            if(!input.stale_this && incoming.stale_this)
            {
                input.stale_this = incoming.stale_this;
                changed = true;
            }
            return changed;
        }

        template <typename Map> void invalidate(Map &slots, const Expr *call)
        {
            for(auto &entry: slots)
                if(!entry.second)
                    entry.second = call;
        }

        const Expr *copy_source(const Expr *expr)
        {
            if(!expr)
                return nullptr;
            expr = expr->IgnoreParenImpCasts();
            if(auto *ctor = llvm::dyn_cast<CXXConstructExpr>(expr);
               ctor && ctor->getConstructor()->isCopyOrMoveConstructor())
                return copy_source(ctor->getArg(0));
            return expr;
        }

        const DeclRefExpr *variable(const Expr *expr)
        {
            expr = copy_source(expr);
            if(!expr)
                return nullptr;
            return llvm::dyn_cast<DeclRefExpr>(expr);
        }

        const VarDecl *local(const Expr *expr)
        {
            const auto *ref = variable(expr);
            return ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
        }

        std::optional<FieldSlot> field_slot(const Expr *expr)
        {
            auto *member =
                llvm::dyn_cast_or_null<MemberExpr>(copy_source(expr));
            if(!member || member->isArrow())
                return std::nullopt;
            auto *owner = local(member->getBase());
            auto *field = llvm::dyn_cast<FieldDecl>(member->getMemberDecl());
            if(!owner || !owner->hasLocalStorage() ||
               owner->getType()->isReferenceType() || !field ||
               classify(field->getType()) != ReferenceKind::Snapshot)
                return std::nullopt;
            return FieldSlot{owner, field};
        }

        const Expr *witness(const State &state, const Expr *source)
        {
            if(auto slot = field_slot(source))
                return state.fields.lookup(*slot);
            if(source && llvm::isa<CXXThisExpr>(source->IgnoreParenImpCasts()))
                return state.stale_this;
            return state.locals.lookup(local(source));
        }

        const Expr *effect(const FunctionCFG &flow, const Stmt *stmt)
        {
            if(!stmt)
                return nullptr;
            if(auto *expr = llvm::dyn_cast<Expr>(stmt);
               expr && flow.calls.contains(expr))
                return expr;
            if(auto *init = llvm::dyn_cast<CXXDefaultInitExpr>(stmt))
                return effect(flow, init->getExpr());
            for(auto *child: stmt->children())
                if(auto *cause = effect(flow, child))
                    return cause;
            return nullptr;
        }

        void store_field(State &state, FieldSlot slot, const Expr *source)
        {
            if(slot.second->getType()->isPointerType() && source &&
               source->isNullPointerConstant(slot.first->getASTContext(),
                                             Expr::NPC_ValueDependentIsNotNull))
                state.fields.erase(slot);
            else
                state.fields[slot] = witness(state, source);
        }

        void store_fields(const FunctionCFG &flow, State &state,
                          const VarDecl *target, const Expr *source)
        {
            auto *record = target->getType()->getAsCXXRecordDecl();
            if(!record || !record->hasDefinition() || record->isUnion())
                return;
            // A direct record copy preserves each field's witness. For a
            // new aggregate, Clang lists base initializers before fields.
            auto *from = local(source);
            const bool copying =
                from && from->hasLocalStorage() &&
                !from->getType()->isReferenceType() &&
                from->getType()->getAsCXXRecordDecl() == record;
            auto *list =
                llvm::dyn_cast_or_null<InitListExpr>(copy_source(source));
            if(list && list->getSemanticForm())
                list = list->getSemanticForm();
            const Expr *later_call = nullptr;
            unsigned later_index = 0;
            if(list)
            {
                // The CFG applies the declaration after evaluating the whole
                // list. A call in a later initializer can already have aged
                // an earlier field by the time its slot is added to State.
                for(unsigned i = list->getNumInits(); i > 0; --i)
                    if((later_call = effect(flow, list->getInit(i - 1))))
                    {
                        later_index = i - 1;
                        break;
                    }
            }
            unsigned index = record->getDefinition()->getNumBases();
            for(auto *field: record->getDefinition()->fields())
            {
                if(field->isUnnamedBitField())
                    continue;
                const Expr *init = list && index < list->getNumInits()
                                       ? list->getInit(index)
                                       : nullptr;
                ++index;
                if(classify(field->getType()) != ReferenceKind::Snapshot)
                    continue;
                FieldSlot dest{target, field};
                if(copying)
                {
                    auto it = state.fields.find({from, field});
                    if(it == state.fields.end())
                        state.fields.erase(dest);
                    else
                        state.fields[dest] = it->second;
                }
                else
                {
                    store_field(state, dest, init);
                    if(later_call && index - 1 < later_index)
                        if(auto it = state.fields.find(dest);
                           it != state.fields.end() && !it->second)
                            it->second = later_call;
                }
            }
        }

        bool snapshot_reference(const VarDecl *var)
        {
            if(!var || !llvm::isa<ParmVarDecl>(var) ||
               !var->getType()->isLValueReferenceType())
                return false;
            auto type = var->getType()->getPointeeType();
            if(type.isConstQualified())
                return false;
            if(type->isPointerType())
                return classify(type) == ReferenceKind::Snapshot;
            auto *record = type->getAsCXXRecordDecl();
            return record && record->getQualifiedNameAsString() == "cl::Value";
        }

        // A direct, unambiguous binding is the only way a callee can
        // preserve this slot. Passing a copy does not repair the original.
        std::optional<unsigned> forwarded_parameter(const CallSite &site,
                                                    const VarDecl *var)
        {
            // Reloading a field through a local reference cannot repair
            // the reference's own address inside a movable object.
            if(var->getType()->isReferenceType() && !snapshot_reference(var))
                return std::nullopt;
            const auto *callee = site.callee;
            const auto *method = llvm::dyn_cast<CXXMethodDecl>(callee);
            unsigned offset = llvm::isa<CXXOperatorCallExpr>(site.expr) &&
                                      method &&
                                      method->isImplicitObjectMemberFunction()
                                  ? 1
                                  : 0;
            std::optional<unsigned> result;
            for(unsigned i = 0;
                i < callee->getNumParams() && i + offset < site.args.size();
                ++i)
            {
                if(!snapshot_reference(callee->getParamDecl(i)) ||
                   local(site.args[i + offset]) != var)
                    continue;
                if(result)
                    return std::nullopt;
                result = i;
            }
            return result;
        }

        // No origin means native storage. A present origin uses the same
        // witness as State::locals (nullptr while the address is fresh).
        using Origin = std::optional<const Expr *>;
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

        void store_snapshot(const FunctionCFG &flow, State &state,
                            const VarDecl *target, const Expr *source)
        {
            if(!target || !target->hasLocalStorage())
                return;
            auto type = target->getType();
            if(snapshot_reference(target))
                type = type->getPointeeType();
            auto kind = classify(type);
            if(kind != ReferenceKind::Snapshot)
            {
                if(kind != ReferenceKind::Untracked)
                    return;
                if(!type->isReferenceType() && !type->isPointerType())
                {
                    store_fields(flow, state, target, source);
                    return;
                }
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

            if(type->isPointerType() &&
               (!source || source->isNullPointerConstant(
                               target->getASTContext(),
                               Expr::NPC_ValueDependentIsNotNull)))
            {
                state.locals.erase(target);
                return;
            }

            state.locals[target] = witness(state, source);
        }

        struct Assignment
        {
            const Expr *target;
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

            if(field_slot(target))
                return Assignment{target->IgnoreParenImpCasts(), source};

            // Writing through a reference uses its address, never rebinds it.
            auto *ref = variable(target);
            if(!ref || (ref->getDecl()->getType()->isReferenceType() &&
                        !snapshot_reference(local(ref))))
                return std::nullopt;
            return Assignment{ref, source};
        }

        bool root_reload(const Expr *expr)
        {
            auto *call = llvm::dyn_cast<CXXMemberCallExpr>(
                expr->IgnoreUnlessSpelledInSource());
            if(!call || !call->getMethodDecl() ||
               classify(call->getObjectType()) != ReferenceKind::Handle)
                return false;
            auto name = call->getMethodDecl()->getNameAsString();
            return name == "value" || name == "raw_value" || name == "get" ||
                   name == "extract";
        }

        // Walk backwards from all returns. A root reload cuts off the path:
        // no earlier call on it can leave the output stale. Keep only stable
        // function and parameter identities after releasing the AST.
        void collect_parameter(const FunctionCFG &flow,
                               const ParmVarDecl *param,
                               ReferenceRequirements &requirements)
        {
            llvm::DenseSet<const CFGBlock *> visited;
            std::vector<const CFGBlock *> pending{&flow.cfg->getExit()};
            while(!pending.empty())
            {
                auto *block = pending.back();
                pending.pop_back();
                if(!visited.insert(block).second || block->hasNoReturnElement())
                    continue;
                bool assigned = false;
                for(auto it = block->rbegin(); it != block->rend(); ++it)
                {
                    auto *stmt = flow.statement(*it);
                    if(!stmt)
                        continue;
                    if(auto op = assignment(stmt);
                       op && local(op->target) == param)
                    {
                        if(!root_reload(op->source))
                            requirements.unknown_write = true;
                        assigned = true;
                        break;
                    }
                    if(auto site = call_site(stmt))
                    {
                        auto found = flow.calls.find(site->expr);
                        if(found != flow.calls.end())
                            requirements.calls.push_back(
                                {found->second,
                                 forwarded_parameter(*site, param)});
                    }
                }
                if(!assigned)
                    for(const CFGBlock *pred: block->preds())
                        if(pred && flow.reachable.contains(pred))
                            pending.push_back(pred);
            }
        }

        class FunctionCheck
        {
            const FunctionCFG &flow_;
            const CallGraph &graph_;
            const SafepointAnalysis &analysis_;
            DiagnosticsEngine &diagnostics_;
            llvm::DenseSet<const Expr *> writes_;
            llvm::DenseSet<unsigned> reported_;

            bool managed_receiver_ = false;
            llvm::DenseMap<const CXXThisExpr *, const ValueDecl *> members_;

            void warn(const Expr *use, const Expr *cause,
                      const std::string &description)
            {
                auto location = use->getExprLoc();
                if(!reported_.insert(location.getRawEncoding()).second)
                    return;
                auto callee = flow_.calls.at(cause);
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

            // The CFG supplies one evaluation order. An ordinary argument can
            // also be evaluated before any sibling, even the one on its left.
            void check_arguments(const CallSite &site, const State &state)
            {
                auto *call = site.expr;
                auto args = site.args;
                // Braced initializers are sequenced left to right.
                auto *ctor = llvm::dyn_cast<CXXConstructExpr>(call);
                bool ordered = ctor && ctor->isListInitialization();
                const Expr *receiver = nullptr;
                if(auto *member = llvm::dyn_cast<CXXMemberCallExpr>(call))
                    receiver = member->getImplicitObjectArgument();
                if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(call))
                {
                    // Other operator spellings have their own sequencing rules.
                    if(op->getOperator() != OO_Call)
                        return;
                    receiver = op->getArg(0);
                    args = args.drop_front();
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
                    auto *cause = effect(flow_, arg);
                    if(!cause)
                        continue;
                    if(receiver && snapshot(state, receiver))
                        warn(receiver, cause,
                             "receiver evaluated before a safepointing "
                             "argument");
                    for(auto *other: args)
                    {
                        if(ordered && other == arg)
                            break;
                        if(other != arg && snapshot(state, other))
                            warn(other, cause,
                                 "argument that may be evaluated before a "
                                 "safepointing sibling");
                    }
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
                    auto *stmt = flow_.statement(element);
                    if(!stmt)
                        continue;
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                    {
                        for(auto *d: decl->decls())
                        {
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                                store_snapshot(flow_, state, var,
                                               var->getInit());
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
                    else if(auto *member = llvm::dyn_cast<MemberExpr>(stmt))
                    {
                        if(phase != Phase::Diagnose || writes_.contains(member))
                            continue;
                        if(auto slot = field_slot(member))
                            if(auto *cause = state.fields.lookup(*slot))
                                warn(member, cause,
                                     "managed field '" +
                                         slot->first->getNameAsString() + "." +
                                         slot->second->getNameAsString() + "'");
                    }
                    else if(auto *ref = llvm::dyn_cast<DeclRefExpr>(stmt))
                    {
                        if(phase == Phase::Diagnose && !writes_.contains(ref))
                        {
                            if(auto *cause = state.locals.lookup(local(ref)))
                            {
                                auto type = ref->getDecl()->getType();
                                std::string kind = "managed value '";
                                if(snapshot_reference(local(ref)))
                                    type = type->getPointeeType();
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
                    else if(auto site = call_site(stmt))
                    {
                        auto *call = site->expr;
                        if(phase == Phase::Diagnose)
                            check_arguments(*site, state);
                        if(flow_.calls.contains(call))
                        {
                            if(managed_receiver_ && !state.stale_this)
                                state.stale_this = call;
                            auto id = flow_.calls.at(call);
                            for(auto &[var, cause]: state.locals)
                            {
                                if(cause)
                                    continue;
                                auto index = forwarded_parameter(*site, var);
                                if(!index ||
                                   !analysis_.preserves_freshness(id, *index))
                                    cause = call;
                            }
                            invalidate(state.fields, call);
                        }
                    }
                    if(auto op = assignment(stmt))
                    {
                        if(auto slot = field_slot(op->target))
                            store_field(state, *slot, op->source);
                        else
                            store_snapshot(flow_, state, local(op->target),
                                           op->source);
                    }
                }
            }

        public:
            FunctionCheck(const FunctionCFG &flow, const CallGraph &graph,
                          const SafepointAnalysis &analysis,
                          DiagnosticsEngine &diagnostics)
                : flow_(flow), graph_(graph), analysis_(analysis),
                  diagnostics_(diagnostics)
            {
            }

            static void seed_lambda_captures(const FunctionDecl &fn,
                                             State &entry)
            {
                auto *method = llvm::dyn_cast<CXXMethodDecl>(&fn);
                if(!method || !isLambdaCallOperator(method))
                    return;
                auto *closure = method->getParent();
                for(const auto &capture: closure->captures())
                {
                    if(!capture.capturesVariable())
                        continue;
                    auto *var =
                        llvm::dyn_cast<VarDecl>(capture.getCapturedVar());
                    if(var &&
                       classify(var->getType()) == ReferenceKind::Snapshot)
                        entry.locals.try_emplace(var, nullptr);
                }
            }

            void run(const FunctionDecl &fn)
            {
                const auto &cfg = *flow_.cfg;
                const auto &blocks = flow_.reachable;
                if(auto *method = llvm::dyn_cast<CXXMethodDecl>(&fn))
                    managed_receiver_ = !method->isStatic() &&
                                        is_heap_object(method->getParent());

                for(auto *block: blocks)
                {
                    for(const auto &element: *block)
                    {
                        if(auto *stmt = flow_.statement(element))
                        {
                            if(auto *member = llvm::dyn_cast<MemberExpr>(stmt);
                               managed_receiver_ && member &&
                               member->isImplicitAccess())
                                if(auto *self = llvm::dyn_cast<CXXThisExpr>(
                                       member->getBase()
                                           ->IgnoreParenImpCasts()))
                                    members_[self] = member->getMemberDecl();
                            if(auto op = assignment(stmt))
                                writes_.insert(op->target);
                        }
                    }
                }

                std::vector<State> inputs(cfg.getNumBlockIDs());
                auto &entry = inputs[cfg.getEntry().getBlockID()];
                // Capture reads in the call operator name the captured
                // VarDecl. Their state belongs to this invocation only.
                seed_lambda_captures(fn, entry);
                for(auto *param: fn.parameters())
                {
                    auto type = param->getType();
                    auto kind = classify(type);
                    if(kind == ReferenceKind::Snapshot ||
                       snapshot_reference(param) ||
                       (type->isReferenceType() &&
                        is_heap_object(
                            type->getPointeeType()->getAsCXXRecordDecl())))
                        entry.locals[param] = nullptr;
                    else if(kind == ReferenceKind::Untracked)
                        store_fields(flow_, entry, param, nullptr);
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

    void collect_reference_requirements(clang::FunctionDecl &function,
                                        FunctionId id, const FunctionCFG &flow,
                                        CallGraph &graph)
    {
        for(unsigned i = 0; i < function.getNumParams(); ++i)
        {
            auto *param = function.getParamDecl(i);
            if(snapshot_reference(param))
                collect_parameter(flow, param, graph.requirements({id, i}));
        }
    }

    void check_function(clang::FunctionDecl &function, const FunctionCFG &flow,
                        const CallGraph &graph,
                        const SafepointAnalysis &analysis)
    {
        auto &context = function.getASTContext();
        FunctionCheck(flow, graph, analysis, context.getDiagnostics())
            .run(function);
    }
}  // namespace cloverlint
