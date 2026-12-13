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

        template <typename Visit>
        bool visit_effects(const FunctionCFG &flow, const Stmt *stmt,
                           const Visit &visit)
        {
            if(!stmt)
                return false;
            if(auto *expr = llvm::dyn_cast<Expr>(stmt);
               expr && flow.calls.contains(expr) && visit(expr))
                return true;
            if(auto *init = llvm::dyn_cast<CXXDefaultInitExpr>(stmt))
                return visit_effects(flow, init->getExpr(), visit);
            for(auto *child: stmt->children())
                if(visit_effects(flow, child, visit))
                    return true;
            return false;
        }

        const Expr *effect(const FunctionCFG &flow, const Stmt *stmt)
        {
            const Expr *cause = nullptr;
            visit_effects(flow, stmt, [&](const Expr *call) {
                cause = call;
                return true;
            });
            return cause;
        }

        const Expr *unwrap_initializer(const Expr *expr)
        {
            if(auto *init = llvm::dyn_cast_or_null<CXXDefaultInitExpr>(expr))
                return init->getExpr();
            return expr;
        }

        const InitListExpr *semantic_initializers(const Expr *expr)
        {
            auto *list = llvm::dyn_cast_or_null<InitListExpr>(
                copy_source(unwrap_initializer(expr)));
            if(list && list->getSemanticForm())
                return list->getSemanticForm();
            return list;
        }

        struct FieldInitializer
        {
            const FieldDecl *field;
            const Expr *value;
            unsigned index;
        };

        template <typename Visit>
        void for_each_field_initializer(const RecordDecl &record,
                                        const InitListExpr *list,
                                        const Visit &visit)
        {
            auto *cxx = llvm::dyn_cast<CXXRecordDecl>(&record);
            unsigned index = cxx ? cxx->getNumBases() : 0;
            for(auto *field: record.fields())
            {
                if(field->isUnnamedBitField())
                    continue;
                visit(FieldInitializer{field,
                                       list && index < list->getNumInits()
                                           ? list->getInit(index)
                                           : nullptr,
                                       index});
                ++index;
            }
        }

        // Clang applies a declaration after evaluating its initializer list.
        // Visit calls from the last clause back to the requested boundary.
        template <typename Visit>
        void visit_initializer_effects(const FunctionCFG &flow,
                                       const InitListExpr &list, unsigned begin,
                                       const Visit &visit)
        {
            for(unsigned i = list.getNumInits(); i > begin; --i)
                if(visit_effects(
                       flow, list.getInit(i - 1),
                       [&](const Expr *call) { return visit(i - 1, call); }))
                    return;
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
            auto *list = semantic_initializers(source);
            const Expr *later_call = nullptr;
            unsigned later_index = 0;
            if(list)
                visit_initializer_effects(flow, *list, 0,
                                          [&](unsigned i, const Expr *call) {
                                              later_index = i;
                                              later_call = call;
                                              return true;
                                          });
            for_each_field_initializer(
                *record->getDefinition(), list, [&](FieldInitializer init) {
                    if(classify(init.field->getType()) !=
                       ReferenceKind::Snapshot)
                        return;
                    FieldSlot dest{target, init.field};
                    if(copying)
                    {
                        auto it = state.fields.find({from, init.field});
                        if(it == state.fields.end())
                            state.fields.erase(dest);
                        else
                            state.fields[dest] = it->second;
                    }
                    else
                    {
                        store_field(state, dest, init.value);
                        if(later_call && init.index < later_index)
                            if(auto it = state.fields.find(dest);
                               it != state.fields.end() && !it->second)
                                it->second = later_call;
                    }
                });
        }

        bool writable_snapshot_reference(QualType type)
        {
            if(!type->isLValueReferenceType())
                return false;
            type = type->getPointeeType();
            if(type.isConstQualified())
                return false;
            if(type->isPointerType())
                return classify(type) == ReferenceKind::Snapshot;
            auto *record = type->getAsCXXRecordDecl();
            return record && record->getQualifiedNameAsString() == "cl::Value";
        }

        bool snapshot_reference(const VarDecl *var)
        {
            return var && llvm::isa<ParmVarDecl>(var) &&
                   writable_snapshot_reference(var->getType());
        }

        const CXXRecordDecl *direct_record(QualType type)
        {
            if(type->isPointerType() || type->isLValueReferenceType())
                type = type->getPointeeType();
            if(type.isConstQualified())
                return nullptr;
            auto *record = type->getAsCXXRecordDecl();
            if(!record || !(record = record->getDefinition()) ||
               !record->isAggregate() || record->isUnion() ||
               record->getNumBases() != 0 || is_heap_object(record))
                return nullptr;
            return record;
        }

        bool writable_field(QualType owner, const FieldDecl &field)
        {
            if(writable_snapshot_reference(field.getType()))
                return true;
            return (owner->isPointerType() || owner->isLValueReferenceType()) &&
                   !field.getType().isConstQualified() &&
                   classify(field.getType()) == ReferenceKind::Snapshot;
        }

        // The second component is null for a scalar slot. For aggregate
        // fields it names the field in this AST, never in a stored summary.
        using Slot = FieldSlot;

        std::optional<FieldInitializer>
        field_initializer(const InitListExpr *list, const FieldDecl &field)
        {
            std::optional<FieldInitializer> result;
            if(list)
                for_each_field_initializer(
                    *field.getParent(), list, [&](FieldInitializer init) {
                        if(init.field == &field && init.value)
                            result = init;
                    });
            return result;
        }

        std::optional<Slot> resolved_slot(const Expr *expr, unsigned depth = 0);

        std::optional<Slot> reference_binding(FieldInitializer init,
                                              unsigned depth = 0)
        {
            if(!init.field->getType()->isReferenceType())
                return std::nullopt;
            return resolved_slot(unwrap_initializer(init.value), depth + 1);
        }

        std::optional<Slot> record_slot(const Expr *arg, const FieldDecl *field,
                                        unsigned depth)
        {
            // Reference members of a temporary bind directly to their
            // initializer. Value members of a temporary cannot write back.
            if(depth > 8)
                return std::nullopt;
            if(auto init =
                   field_initializer(semantic_initializers(arg), *field))
            {
                if(writable_snapshot_reference(field->getType()))
                    return reference_binding(*init, depth);
                return std::nullopt;
            }
            const Expr *record = copy_source(arg);
            if(auto *op = llvm::dyn_cast_or_null<UnaryOperator>(record);
               op &&
               (op->getOpcode() == UO_AddrOf || op->getOpcode() == UO_Deref))
                record = op->getSubExpr();
            auto *var = local(record);
            auto *type = var ? direct_record(var->getType()) : nullptr;
            if(!var || !var->hasLocalStorage() || !type ||
               type->getCanonicalDecl() !=
                   field->getParent()->getCanonicalDecl())
                return std::nullopt;
            if((var->getType()->isPointerType() ||
                var->getType()->isReferenceType()) &&
               !llvm::isa<ParmVarDecl>(var))
                return std::nullopt;
            if(writable_snapshot_reference(field->getType()) &&
               !llvm::isa<ParmVarDecl>(var))
            {
                if(auto init = field_initializer(
                       semantic_initializers(var->getInit()), *field))
                    return reference_binding(*init, depth);
                if(local(var->getInit()) != var)
                    return record_slot(var->getInit(), field, depth + 1);
                return std::nullopt;
            }
            return Slot{var, field};
        }

        std::optional<Slot> resolved_slot(const Expr *expr, unsigned depth)
        {
            if(auto *var = local(expr);
               var && var->hasLocalStorage() &&
               (snapshot_reference(var) ||
                classify(var->getType()) == ReferenceKind::Snapshot))
                return Slot{var, nullptr};
            auto *member =
                llvm::dyn_cast_or_null<MemberExpr>(copy_source(expr));
            auto *field =
                member ? llvm::dyn_cast<FieldDecl>(member->getMemberDecl())
                       : nullptr;
            if(field && (writable_snapshot_reference(field->getType()) ||
                         classify(field->getType()) == ReferenceKind::Snapshot))
                return record_slot(member->getBase(), field, depth + 1);
            return std::nullopt;
        }

        unsigned argument_offset(const CallSite &site)
        {
            auto *method = llvm::dyn_cast_or_null<CXXMethodDecl>(site.callee);
            return llvm::isa<CXXOperatorCallExpr>(site.expr) && method &&
                           method->isImplicitObjectMemberFunction()
                       ? 1
                       : 0;
        }

        // Require a unique binding. Multiple arguments may alias the same
        // slot, in which case a summary for just one of them is insufficient.
        std::optional<ParameterSlot> forwarded_parameter(const CallSite &site,
                                                         Slot slot)
        {
            unsigned offset = argument_offset(site);
            std::optional<ParameterSlot> result;
            for(unsigned i = 0; i < site.callee->getNumParams() &&
                                i + offset < site.args.size();
                ++i)
            {
                auto *param = site.callee->getParamDecl(i);
                auto *arg = site.args[i + offset];
                if(snapshot_reference(param) && resolved_slot(arg) == slot)
                {
                    if(result)
                        return std::nullopt;
                    result = ParameterSlot{i};
                }
                if(const auto *record = direct_record(param->getType()))
                    for(auto *field: record->fields())
                        if(writable_field(param->getType(), *field) &&
                           record_slot(arg, field, 0) == slot)
                        {
                            if(result)
                                return std::nullopt;
                            result = ParameterSlot{i, field->getFieldIndex()};
                        }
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

            if(field_slot(target) ||
               (resolved_slot(target) &&
                llvm::isa<MemberExpr>(target->IgnoreParenImpCasts())))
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
            auto *call = expr ? llvm::dyn_cast<CXXMemberCallExpr>(
                                    expr->IgnoreUnlessSpelledInSource())
                              : nullptr;
            if(!call || !call->getMethodDecl() ||
               classify(call->getObjectType()) != ReferenceKind::Handle)
                return false;
            auto name = call->getMethodDecl()->getNameAsString();
            return name == "value" || name == "raw_value" || name == "get" ||
                   name == "extract";
        }

        // Use the same by-value result convention as the forward checker,
        // but only after proving the prefix cannot reach a safepoint.
        bool value_call_result(const Expr *source)
        {
            auto *call = llvm::dyn_cast_or_null<CallExpr>(copy_source(source));
            if(!call || !call->isPRValue())
                return false;
            auto *record = call->getType()->getAsCXXRecordDecl();
            return record && record->getQualifiedNameAsString() == "cl::Value";
        }

        struct UnmodeledBindings
        {
            llvm::DenseSet<const VarDecl *> records;
            llvm::DenseSet<Slot> aliased_slots;

            bool contains(Slot slot) const
            {
                return aliased_slots.contains(slot) ||
                       (slot.second && records.contains(slot.first));
            }
        };

        enum class AggregatePosition
        {
            Direct,
            Nested
        };

        void record_aggregate_aliases(const InitListExpr &list,
                                      UnmodeledBindings &bindings,
                                      AggregatePosition position)
        {
            const bool direct = position == AggregatePosition::Direct &&
                                direct_record(list.getType());
            if(auto *record = list.getType()->getAsCXXRecordDecl();
               record && (record = record->getDefinition()) &&
               !record->isUnion())
                for_each_field_initializer(
                    *record, &list, [&](FieldInitializer init) {
                        if(direct &&
                           writable_snapshot_reference(init.field->getType()))
                            return;
                        if(auto slot = reference_binding(init))
                            bindings.aliased_slots.insert(*slot);
                    });

            // The write resolver handles direct reference members. A
            // subaggregate may bind the same slot through an unmodeled path.
            for(const auto *init: list.inits())
                if(auto *nested = semantic_initializers(init))
                    record_aggregate_aliases(*nested, bindings,
                                             AggregatePosition::Nested);
        }

        // Freshness proofs require scalar and field writes to reach slots
        // through bindings we can follow. Detect unmodeled local aliases and
        // record rebindings without general points-to analysis.
        UnmodeledBindings unmodeled_bindings(const FunctionCFG &flow)
        {
            UnmodeledBindings result;
            auto record = [&](const Expr *expr) {
                expr = copy_source(expr);
                if(auto *op = llvm::dyn_cast_or_null<UnaryOperator>(expr);
                   op && (op->getOpcode() == UO_AddrOf ||
                          op->getOpcode() == UO_Deref))
                    expr = op->getSubExpr();
                if(auto *var = local(expr);
                   var && direct_record(var->getType()))
                    result.records.insert(var);
            };
            auto record_alias = [&](const Expr *expr) {
                if(auto slot = resolved_slot(expr))
                    result.aliased_slots.insert(*slot);
            };
            for(auto *block: flow.reachable)
                for(const auto &element: *block)
                {
                    auto *stmt = flow.statement(element);
                    if(!stmt)
                        continue;
                    if(auto *list = llvm::dyn_cast<InitListExpr>(stmt))
                        record_aggregate_aliases(*semantic_initializers(list),
                                                 result,
                                                 AggregatePosition::Direct);
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                        for(auto *d: decl->decls())
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                            {
                                if(var->getType()->isPointerType() ||
                                   var->getType()->isReferenceType())
                                    record(var->getInit());
                                if(var->getType()->isReferenceType())
                                    record_alias(var->getInit());
                            }
                    if(auto *op = llvm::dyn_cast<UnaryOperator>(stmt))
                    {
                        if(op->getOpcode() == UO_AddrOf)
                            record_alias(op->getSubExpr());
                        if(op->isIncrementDecrementOp() ||
                           (op->getOpcode() == UO_AddrOf &&
                            op->getSubExpr()->getType()->isPointerType()))
                            record(op->getSubExpr());
                    }
                    if(auto *op = llvm::dyn_cast<BinaryOperator>(stmt);
                       op && op->isAssignmentOp() &&
                       op->getLHS()->getType()->isPointerType())
                    {
                        record(op->getLHS());
                        record(op->getRHS());
                    }
                    if(auto site = call_site(stmt); site && site->callee)
                    {
                        unsigned offset = argument_offset(*site);
                        for(unsigned i = 0; i < site->callee->getNumParams() &&
                                            i + offset < site->args.size();
                            ++i)
                        {
                            auto type =
                                site->callee->getParamDecl(i)->getType();
                            if(type->isReferenceType() &&
                               type->getPointeeType()->isPointerType())
                            {
                                auto *arg = site->args[i + offset];
                                if(auto *var = local(arg);
                                   var && direct_record(var->getType()))
                                    result.records.insert(var);
                            }
                        }
                    }
                }
            return result;
        }

        bool overwrites_record(const Stmt *stmt, const VarDecl *owner)
        {
            auto *call = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
            if(!call || call->getOperator() != OO_Equal)
                return false;
            const Expr *target = copy_source(call->getArg(0));
            if(auto *op = llvm::dyn_cast<UnaryOperator>(target);
               op && op->getOpcode() == UO_Deref)
                target = op->getSubExpr();
            return local(target) == owner;
        }

        // Trace the value in the output slot backwards. A copy changes the
        // slot whose freshness we need. A root reload ends that requirement.
        // Include the slot in the visited key because two return paths can
        // copy from different fields at the same CFG join.
        void collect_parameter(const FunctionCFG &flow, Slot output,
                               const UnmodeledBindings &unmodeled,
                               ReferenceRequirements &requirements)
        {
            // A null slot means the remaining prefix must be safepoint-free.
            constexpr Slot clean_prefix{nullptr, nullptr};
            using Position = std::pair<const CFGBlock *, Slot>;
            llvm::DenseSet<Position> visited;
            std::vector<Position> pending{{&flow.cfg->getExit(), output}};
            while(!pending.empty())
            {
                auto [block, slot] = pending.back();
                pending.pop_back();
                if(!visited.insert({block, slot}).second ||
                   block->hasNoReturnElement())
                    continue;
                if(unmodeled.contains(slot))
                {
                    requirements.unknown_write = true;
                    return;
                }
                bool resolved = false;
                for(auto it = block->rbegin(); it != block->rend(); ++it)
                {
                    auto *stmt = flow.statement(*it);
                    if(!stmt)
                        continue;
                    if(slot == clean_prefix)
                    {
                        if(auto site = call_site(stmt))
                            if(auto found = flow.calls.find(site->expr);
                               found != flow.calls.end())
                                requirements.calls.push_back(
                                    {found->second, std::nullopt});
                        continue;
                    }
                    const Expr *source = nullptr;
                    bool writes = false;
                    if(auto op = assignment(stmt))
                    {
                        if(resolved_slot(op->target) == slot)
                        {
                            source = op->source;
                            writes = true;
                        }
                    }
                    if(slot.second && overwrites_record(stmt, slot.first))
                    {
                        // The whole aggregate may overwrite this field even
                        // through a pointer or reference parameter.
                        requirements.unknown_write = true;
                        return;
                    }
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                        for(auto *d: decl->decls())
                            if(d == slot.first)
                            {
                                source = slot.first->getInit();
                                if(slot.second)
                                {
                                    auto *list = semantic_initializers(source);
                                    auto init =
                                        field_initializer(list, *slot.second);
                                    source = init ? init->value : nullptr;
                                    if(init)
                                        visit_initializer_effects(
                                            flow, *list, init->index + 1,
                                            [&](unsigned, const Expr *call) {
                                                requirements.calls.push_back(
                                                    {flow.calls.at(call),
                                                     std::nullopt});
                                                return false;
                                            });
                                }
                                writes = true;
                                break;
                            }
                    if(writes)
                    {
                        if(root_reload(source))
                        {
                            resolved = true;
                            break;
                        }
                        auto previous = resolved_slot(source);
                        if(previous && !unmodeled.contains(*previous))
                            slot = *previous;
                        else if(!previous && value_call_result(source))
                            slot = clean_prefix;
                        else
                        {
                            requirements.unknown_write = true;
                            return;
                        }
                        continue;
                    }
                    if(auto site = call_site(stmt))
                    {
                        auto found = flow.calls.find(site->expr);
                        if(found != flow.calls.end())
                            requirements.calls.push_back(
                                {found->second,
                                 forwarded_parameter(*site, slot)});
                    }
                }
                if(resolved)
                    continue;
                if(block == &flow.cfg->getEntry() && slot != output &&
                   slot != clean_prefix)
                {
                    requirements.unknown_write = true;
                    return;
                }
                for(const CFGBlock *pred: block->preds())
                    if(pred && flow.reachable.contains(pred))
                        pending.emplace_back(pred, slot);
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
                                auto index =
                                    forwarded_parameter(*site, {var, nullptr});
                                if(!index ||
                                   !analysis_.preserves_freshness(id, *index))
                                    cause = call;
                            }
                            for(auto &[field, cause]: state.fields)
                                if(!cause)
                                {
                                    auto index =
                                        forwarded_parameter(*site, field);
                                    if(!index || !analysis_.preserves_freshness(
                                                     id, *index))
                                        cause = call;
                                }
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
        std::optional<UnmodeledBindings> unmodeled;
        auto collect = [&](unsigned parameter, const VarDecl *var,
                           const FieldDecl *field) {
            if(!unmodeled)
                unmodeled.emplace(unmodeled_bindings(flow));
            ParameterSlot key{parameter};
            if(field)
                key.field = field->getFieldIndex();
            collect_parameter(flow, {var, field}, *unmodeled,
                              graph.requirements({id, key}));
        };
        for(unsigned i = 0; i < function.getNumParams(); ++i)
        {
            auto *param = function.getParamDecl(i);
            if(snapshot_reference(param))
                collect(i, param, nullptr);
            if(const auto *record = direct_record(param->getType()))
                for(auto *field: record->fields())
                    if(writable_field(param->getType(), *field))
                        collect(i, param, field);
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
