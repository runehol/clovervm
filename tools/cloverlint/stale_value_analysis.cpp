#include "stale_value_analysis.h"

#include "clover_types.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTLambda.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/Analyses/ExprMutationAnalyzer.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallBitVector.h>

#include <map>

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

        // Start at the entry. A block's first incoming state must reach its
        // successors even when it contains no tracked slots.
        template <typename Facts, typename Transfer>
        void propagate(const FunctionCFG &flow, std::vector<Facts> &inputs,
                       const Transfer &transfer)
        {
            std::queue<const CFGBlock *> pending;
            llvm::DenseSet<const CFGBlock *> reached;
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
                for(const CFGBlock *succ: block->succs())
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

        using FieldSlot = std::pair<const VarDecl *, const FieldDecl *>;

        // A null witness means the local holds a valid snapshot. Absent
        // variables hold no snapshot on this path (e.g. a null pointer).
        struct State
        {
            llvm::DenseMap<const VarDecl *, const Expr *> locals;
            llvm::DenseMap<FieldSlot, const Expr *> fields;
            llvm::DenseMap<const Expr *, const Expr *> temporaries;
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
            changed |= merge_slots(input.temporaries, incoming.temporaries);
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

        // Keep the evaluated value until the declaration consumes it. Later
        // clauses may change its source or cross a safepoint on another block.
        struct InitializerReads
        {
            llvm::DenseSet<const Expr *> reads;

            explicit InitializerReads(const FunctionCFG &flow)
            {
                for(auto *block: flow.reachable)
                    for(const auto &element: *block)
                    {
                        auto *decl = llvm::dyn_cast_or_null<DeclStmt>(
                            flow.statement(element));
                        if(!decl)
                            continue;
                        for(auto *d: decl->decls())
                        {
                            auto *var = llvm::dyn_cast<VarDecl>(d);
                            if(!var || !var->hasInit())
                                continue;
                            auto *list = semantic_initializers(var->getInit());
                            auto *record = var->getType()->getAsCXXRecordDecl();
                            if(!list || !record || record->isUnion())
                                continue;
                            for_each_field_initializer(
                                *record->getDefinition(), list,
                                [&](FieldInitializer init) {
                                    if(init.value &&
                                       classify(init.field->getType()) ==
                                           ReferenceKind::Snapshot)
                                        reads.insert(copy_source(init.value));
                                });
                        }
                    }
            }

            template <typename Facts, typename Read>
            void capture(const Stmt *stmt, Facts &state, const Read &read) const
            {
                if(auto *expr = llvm::dyn_cast<Expr>(stmt);
                   expr && reads.contains(expr))
                    state.temporaries[expr] = read(expr);
            }
        };

        template <typename Facts, typename Value>
        Value consume_initializer(Facts &state, const Expr *source,
                                  Value fallback)
        {
            auto it = state.temporaries.find(copy_source(source));
            if(it == state.temporaries.end())
                return fallback;
            auto value = std::move(it->second);
            state.temporaries.erase(it);
            return value;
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

        void store_fields(State &state, const VarDecl *target,
                          const Expr *source)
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
                        if(auto it = state.fields.find(dest);
                           it != state.fields.end())
                            it->second = consume_initializer(state, init.value,
                                                             it->second);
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

        // A null field identifies the whole variable. For aggregate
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

        void store_snapshot(State &state, const VarDecl *target,
                            const Expr *source)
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
                    store_fields(state, target, source);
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

        // A writer to a whole object can overwrite any of its fields.
        // A writer to one field does not affect its siblings.
        class UnmodeledBindings
        {
            llvm::DenseSet<Slot> storage_;

        public:
            bool contains(Slot slot) const
            {
                return storage_.contains(slot) ||
                       (slot.second &&
                        storage_.contains({slot.first, nullptr}));
            }

            enum class Access
            {
                Reference,
                Pointer,
                Address
            };

            void bind(const Expr *source, QualType binding)
            {
                if(!binding->isReferenceType() && !binding->isPointerType())
                    return;
                if(binding->getPointeeType().isConstQualified())
                    return;
                bind(source, binding->isReferenceType() ? Access::Reference
                                                        : Access::Pointer);
            }

            void bind(const Expr *source, Access access)
            {
                source = copy_source(unwrap_initializer(source));
                if(!source)
                    return;
                if(auto *choice = llvm::dyn_cast<ConditionalOperator>(source))
                {
                    bind(choice->getTrueExpr(), access);
                    bind(choice->getFalseExpr(), access);
                    return;
                }
                // Copying a pointer aliases its pointee. Only a reference
                // to the pointer can change the pointer slot itself.
                if(access != Access::Pointer)
                    if(auto slot = resolved_slot(source))
                    {
                        storage_.insert(*slot);
                        return;
                    }
                if(auto *op = llvm::dyn_cast<UnaryOperator>(source);
                   op && (op->getOpcode() == UO_AddrOf ||
                          op->getOpcode() == UO_Deref))
                    source = op->getSubExpr();
                if(access == Access::Address &&
                   !source->getType()->isPointerType())
                    return;
                auto *owner = local(source);
                if(!owner || !owner->hasLocalStorage())
                    return;
                auto *record = direct_record(owner->getType());
                if(!record)
                    return;
                storage_.insert({owner, nullptr});
                // A reference member can also write outside its owner.
                for(auto *field: record->fields())
                    if(writable_snapshot_reference(field->getType()))
                        if(auto target = record_slot(source, field, 0))
                            storage_.insert(*target);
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
                        auto type = init.field->getType();
                        if(direct && writable_snapshot_reference(type) &&
                           reference_binding(init))
                            return;
                        bindings.bind(init.value, type);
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
            for(auto *block: flow.reachable)
                for(const auto &element: *block)
                {
                    auto *stmt = flow.statement(element);
                    if(!stmt)
                        continue;
                    if(auto *lambda = llvm::dyn_cast<LambdaExpr>(stmt))
                    {
                        ExprMutationAnalyzer mutations(
                            *lambda->getBody(),
                            lambda->getLambdaClass()->getASTContext());
                        auto init = lambda->capture_init_begin();
                        for(const auto &capture: lambda->captures())
                        {
                            auto *binding = *init++;
                            if(capture.getCaptureKind() == LCK_ByRef &&
                               capture.capturesVariable() &&
                               mutations.isMutated(capture.getCapturedVar()))
                            {
                                result.bind(
                                    binding,
                                    UnmodeledBindings::Access::Reference);
                            }
                        }
                    }
                    if(auto *list = llvm::dyn_cast<InitListExpr>(stmt))
                        record_aggregate_aliases(*semantic_initializers(list),
                                                 result,
                                                 AggregatePosition::Direct);
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                        for(auto *d: decl->decls())
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                            {
                                result.bind(var->getInit(), var->getType());
                            }
                    if(auto *op = llvm::dyn_cast<UnaryOperator>(stmt))
                    {
                        auto *operand = op->getSubExpr();
                        if(op->getOpcode() == UO_AddrOf)
                        {
                            // Direct record addresses can be forwarded to
                            // modeled calls. Escaping pointers are handled
                            // at their binding sites.
                            result.bind(operand,
                                        UnmodeledBindings::Access::Address);
                        }
                        if(op->isIncrementDecrementOp())
                            result.bind(operand, operand->getType());
                    }
                    if(auto *op = llvm::dyn_cast<BinaryOperator>(stmt);
                       op && op->isAssignmentOp() &&
                       op->getLHS()->getType()->isPointerType())
                    {
                        auto type = op->getLHS()->getType();
                        result.bind(op->getLHS(), type);
                        result.bind(op->getRHS(), type);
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
                                result.bind(site->args[i + offset],
                                            type->getPointeeType());
                            }
                        }
                    }
                }
            return result;
        }

        // A snapshot can depend on one fresh input and a set of call
        // guarantees. Two different inputs cannot prove a single output.
        struct Freshness
        {
            bool unknown = false;
            Slot origin{};
            llvm::SmallBitVector calls;

            static Freshness unproven()
            {
                Freshness result;
                result.unknown = true;
                return result;
            }

            void require(unsigned index)
            {
                if(calls.size() <= index)
                    calls.resize(index + 1);
                calls.set(index);
            }

            bool join(const Freshness &other)
            {
                if(unknown)
                    return false;
                if(other.unknown || (origin.first && other.origin.first &&
                                     origin != other.origin))
                {
                    unknown = true;
                    return true;
                }
                bool changed = !origin.first && other.origin.first;
                if(changed)
                    origin = other.origin;
                if(!other.calls.subsetOf(calls))
                {
                    calls |= other.calls;
                    changed = true;
                }
                return changed;
            }
        };

        struct SummaryState
        {
            llvm::DenseMap<Slot, Freshness> slots;
            llvm::DenseMap<const Expr *, Freshness> temporaries;
            Freshness prefix;
        };

        bool merge(SummaryState &input, const SummaryState &incoming)
        {
            bool changed = input.prefix.join(incoming.prefix);
            auto join = [&](auto &dest, const auto &source) {
                for(const auto &[key, value]: source)
                {
                    auto [it, inserted] = dest.try_emplace(key, value);
                    changed |= inserted || it->second.join(value);
                }
            };
            join(input.slots, incoming.slots);
            join(input.temporaries, incoming.temporaries);
            return changed;
        }

        class WritebackAnalysis
        {
            const FunctionCFG &flow_;
            UnmodeledBindings unmodeled_;
            InitializerReads reads_;
            std::map<std::pair<FunctionId, std::optional<ParameterSlot>>,
                     unsigned>
                indices_;
            std::vector<ReferenceCall> calls_;

            unsigned requirement(FunctionId callee,
                                 std::optional<ParameterSlot> forwarded)
            {
                auto [it, inserted] = indices_.try_emplace(
                    std::make_pair(callee, forwarded), calls_.size());
                if(inserted)
                    calls_.push_back({callee, forwarded});
                return it->second;
            }

            Freshness read(const SummaryState &state, const Expr *source) const
            {
                if(root_reload(source))
                    return {};
                if(auto slot = resolved_slot(source);
                   slot && !unmodeled_.contains(*slot))
                {
                    if(auto it = state.slots.find(*slot);
                       it != state.slots.end())
                        return it->second;
                }
                if(source && value_call_result(source))
                    return state.prefix;
                return Freshness::unproven();
            }

            void declare(SummaryState &state, const VarDecl &var)
            {
                if(!var.hasLocalStorage() || var.getType()->isReferenceType())
                    return;
                auto *source = var.getInit();
                if(classify(var.getType()) == ReferenceKind::Snapshot)
                {
                    state.slots[{&var, nullptr}] = read(state, source);
                    return;
                }
                auto *record = direct_record(var.getType());
                if(!record || var.getType()->isPointerType())
                    return;
                for_each_field_initializer(
                    *record, semantic_initializers(source),
                    [&](FieldInitializer init) {
                        if(classify(init.field->getType()) ==
                           ReferenceKind::Snapshot)
                            state.slots[{&var, init.field}] =
                                consume_initializer(state, init.value,
                                                    Freshness::unproven());
                    });
            }

            void transfer(const CFGBlock &block, SummaryState &state)
            {
                for(const auto &element: block)
                {
                    auto *stmt = flow_.statement(element);
                    if(!stmt)
                        continue;
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                        for(auto *d: decl->decls())
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                                declare(state, *var);
                    if(auto site = call_site(stmt);
                       site && flow_.calls.contains(site->expr))
                    {
                        auto id = flow_.calls.at(site->expr);
                        auto plain = requirement(id, std::nullopt);
                        state.prefix.require(plain);
                        for(auto &[expr, value]: state.temporaries)
                            value.require(plain);
                        for(auto &[slot, value]: state.slots)
                            if(!value.unknown)
                            {
                                auto param = forwarded_parameter(*site, slot);
                                value.require(param ? requirement(id, param)
                                                    : plain);
                            }
                    }
                    if(auto op = assignment(stmt))
                        if(auto slot = resolved_slot(op->target))
                            state.slots[*slot] = read(state, op->source);
                    if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
                       op && op->getOperator() == OO_Equal)
                    {
                        auto *target = copy_source(op->getArg(0));
                        if(auto *deref = llvm::dyn_cast<UnaryOperator>(target);
                           deref && deref->getOpcode() == UO_Deref)
                            target = deref->getSubExpr();
                        if(auto *owner = local(target);
                           owner && direct_record(owner->getType()))
                            for(auto &[slot, value]: state.slots)
                                if(slot.first == owner && slot.second)
                                    value = Freshness::unproven();
                    }
                    reads_.capture(stmt, state, [&](const Expr *expr) {
                        return read(state, expr);
                    });
                }
            }

        public:
            explicit WritebackAnalysis(const FunctionCFG &flow)
                : flow_(flow), unmodeled_(unmodeled_bindings(flow)),
                  reads_(flow)
            {
            }

            void run(const std::vector<std::pair<Slot, ReferenceRequirements *>>
                         &outputs)
            {
                std::vector<SummaryState> inputs(flow_.cfg->getNumBlockIDs());
                auto &entry = inputs[flow_.cfg->getEntry().getBlockID()];
                for(auto [slot, result]: outputs)
                    entry.slots[slot].origin = slot;
                propagate(flow_, inputs,
                          [&](const CFGBlock &block, SummaryState &state) {
                              transfer(block, state);
                          });
                const auto &exit = inputs[flow_.cfg->getExit().getBlockID()];
                for(auto [slot, result]: outputs)
                {
                    auto it = exit.slots.find(slot);
                    if(it == exit.slots.end() || unmodeled_.contains(slot))
                    {
                        result->unknown_write = true;
                        continue;
                    }
                    const auto &value = it->second;
                    result->unknown_write |=
                        value.unknown ||
                        (value.origin.first && value.origin != slot);
                    for(auto index: value.calls.set_bits())
                        result->calls.push_back(calls_[index]);
                }
            }
        };

        class FunctionCheck
        {
            const FunctionCFG &flow_;
            InitializerReads reads_;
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
                    reads_.capture(stmt, state, [&](const Expr *expr) {
                        return witness(state, expr);
                    });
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
                            for(auto &[expr, cause]: state.temporaries)
                                if(expr != call && !cause)
                                    cause = call;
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
                            store_snapshot(state, local(op->target),
                                           op->source);
                    }
                }
            }

        public:
            FunctionCheck(const FunctionCFG &flow, const CallGraph &graph,
                          const SafepointAnalysis &analysis,
                          DiagnosticsEngine &diagnostics)
                : flow_(flow), reads_(flow), graph_(graph), analysis_(analysis),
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
                        store_fields(entry, param, nullptr);
                }

                propagate(flow_, inputs,
                          [&](const CFGBlock &block, State &state) {
                              transfer(block, state, Phase::Propagate);
                          });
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
        std::vector<std::pair<Slot, ReferenceRequirements *>> outputs;
        auto collect = [&](unsigned parameter, const VarDecl *var,
                           const FieldDecl *field) {
            ParameterSlot key{parameter};
            if(field)
                key.field = field->getFieldIndex();
            outputs.emplace_back(Slot{var, field},
                                 &graph.requirements({id, key}));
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
        if(!outputs.empty())
            WritebackAnalysis(flow).run(outputs);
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
