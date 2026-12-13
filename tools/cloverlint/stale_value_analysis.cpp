#include "stale_value_analysis.h"

#include "clover_types.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTLambda.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ParentMap.h>
#include <clang/Analysis/Analyses/ExprMutationAnalyzer.h>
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
            // Const applies to contained storage, never to a referent.
            return (owner->isPointerType() || owner->isLValueReferenceType()) &&
                   (!owner->getPointeeType().isConstQualified() ||
                    field.isMutable()) &&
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
            // A null owner denotes this function's implicit object.
            if(llvm::isa_and_nonnull<CXXThisExpr>(record) &&
               direct_record(record->getType()) == field->getParent())
                return Slot{nullptr, field};
            auto *var = local(record);
            auto *type = var ? direct_record(var->getType()) : nullptr;
            if(!var || !var->hasLocalStorage() || !type ||
               type->getCanonicalDecl() !=
                   field->getParent()->getCanonicalDecl())
                return std::nullopt;
            if(!llvm::isa<ParmVarDecl>(var))
            {
                if(var->getType()->isReferenceType())
                {
                    // References to external records own the field facts
                    // seeded at declaration. Local aliases share their owner.
                    if(local(var->getInit()) ||
                       writable_snapshot_reference(field->getType()))
                        return record_slot(var->getInit(), field, depth + 1);
                    return Slot{var, field};
                }
                if(var->getType()->isPointerType())
                    return std::nullopt;
            }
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

        // Use the same formal storage paths for summaries and call sites.
        // Explicit-object methods already expose the receiver as an argument.
        template <typename Visit>
        void for_parameters(const FunctionDecl &fn, Visit visit)
        {
            if(auto *method = llvm::dyn_cast<CXXMethodDecl>(&fn);
               method && method->isImplicitObjectMemberFunction() &&
               !llvm::isa<CXXConstructorDecl, CXXDestructorDecl>(method) &&
               direct_record(method->getThisType()))
                visit(ParameterSlot::receiver(), method->getThisType(),
                      nullptr);
            for(unsigned i = 0; i < fn.getNumParams(); ++i)
            {
                auto *param = fn.getParamDecl(i);
                visit(ParameterSlot{i}, param->getType(), param);
            }
        }

        const Expr *argument(const CallSite &site, ParameterSlot key)
        {
            if(key.kind == ParameterSlot::Kind::Receiver)
            {
                if(auto *call = llvm::dyn_cast<CXXMemberCallExpr>(site.expr))
                    return call->getImplicitObjectArgument();
                if(argument_offset(site) && !site.args.empty())
                    return site.args.front();
                return nullptr;
            }
            auto i = key.parameter + argument_offset(site);
            return i < site.args.size() ? site.args[i] : nullptr;
        }

        template <typename Visit>
        void for_outputs(ParameterSlot key, QualType type, Visit visit)
        {
            if(writable_snapshot_reference(type))
                visit(key, nullptr);
            if(auto *record = direct_record(type))
                for(auto *field: record->fields())
                    if(writable_field(type, *field))
                        visit(key.member(field->getFieldIndex()), field);
        }

        std::optional<Slot> resolve_storage(const Expr *arg,
                                            const FieldDecl *field)
        {
            return field ? record_slot(arg, field, 0) : resolved_slot(arg);
        }

        // Whole-record operations must reach the same storage as individual
        // member accesses, including through local references and *this.
        template <typename Visit>
        void for_record_storage(const Expr *source, Visit visit)
        {
            if(auto *record = direct_record(source->getType()))
                for(auto *field: record->fields())
                    if(classify(field->getType()) == ReferenceKind::Snapshot ||
                       writable_snapshot_reference(field->getType()))
                        if(auto slot = resolve_storage(source, field))
                            visit(*slot);
        }

        // Multiple writable paths to the same storage are ambiguous.
        std::optional<ParameterSlot> forwarded_parameter(const CallSite &site,
                                                         Slot slot)
        {
            std::optional<ParameterSlot> result;
            bool ambiguous = false;
            for_parameters(*site.callee, [&](ParameterSlot key, QualType type,
                                             const VarDecl *) {
                if(auto *arg = argument(site, key))
                    for_outputs(
                        key, type,
                        [&](ParameterSlot path, const FieldDecl *field) {
                            if(resolve_storage(arg, field) == slot)
                            {
                                ambiguous |= result.has_value();
                                result = path;
                            }
                        });
            });
            return ambiguous ? std::nullopt : result;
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
                if(auto *choice = llvm::dyn_cast_or_null<ConditionalOperator>(
                       copy_source(unwrap_initializer(source))))
                {
                    bind(choice->getTrueExpr(), binding);
                    bind(choice->getFalseExpr(), binding);
                    return;
                }
                if(binding->getPointeeType().isConstQualified())
                {
                    // Even an opaque const view may expose writable referents
                    // and mutable fields. Ordinary value fields stay private.
                    for_outputs(
                        0, binding, [&](ParameterSlot, const FieldDecl *field) {
                            if(auto slot = resolve_storage(source, field))
                                storage_.insert(*slot);
                        });
                    return;
                }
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
                for_record_storage(source,
                                   [&](Slot slot) { storage_.insert(slot); });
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
                                // A direct record reference has a stable
                                // binding followed by record_slot on every
                                // access.
                                if(var->getType()->isLValueReferenceType() &&
                                   classify(
                                       var->getType().getNonReferenceType()) ==
                                       ReferenceKind::Untracked &&
                                   direct_record(var->getType()) &&
                                   local(var->getInit()) &&
                                   direct_record(
                                       local(var->getInit())->getType()) ==
                                       direct_record(var->getType()))
                                    continue;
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

        class EffectBuilder
        {
            const FunctionCFG &flow_;
            EffectProgram &program_;
            UnmodeledBindings unmodeled_;
            InitializerReads reads_;
            llvm::DenseMap<Slot, StorageId> slots_;
            llvm::DenseMap<const Expr *, StorageId> temporaries_;

            template <typename Key>
            StorageId allocate(llvm::DenseMap<Key, StorageId> &ids, Key key)
            {
                auto [it, inserted] = ids.try_emplace(key, program_.size);
                if(inserted)
                    ++program_.size;
                return it->second;
            }

            llvm::DenseMap<const Expr *, StorageId> results_;

            StorageId read(const Expr *source)
            {
                if(!source)
                    return EffectProgram::unknown;
                if(root_reload(source))
                    return EffectProgram::fresh;
                source = copy_source(source);
                if(auto slot = resolved_slot(source))
                    return unmodeled_.contains(*slot) ? EffectProgram::unknown
                                                      : allocate(slots_, *slot);
                // Converting a snapshot preserves its input dependency.
                if(auto *member = llvm::dyn_cast<CXXMemberCallExpr>(source);
                   member && member->getMethodDecl())
                {
                    auto name = member->getMethodDecl()->getNameAsString();
                    if(classify(member->getObjectType()) ==
                           ReferenceKind::Snapshot &&
                       (name == "raw_value" || name == "extract"))
                        return read(member->getImplicitObjectArgument());
                    auto *owner = member->getObjectType()->getAsCXXRecordDecl();
                    if(owner &&
                       (owner->getQualifiedNameAsString() == "cl::Member" ||
                        owner->getQualifiedNameAsString() ==
                            "cl::MemberHeapPtr") &&
                       (name == "value" || name == "raw_value" ||
                        name == "extract" || name == "get"))
                        return EffectProgram::fresh;
                }
                if(auto *call = llvm::dyn_cast<CallExpr>(source))
                {
                    if(auto *method = llvm::dyn_cast_or_null<CXXMethodDecl>(
                           call->getDirectCallee());
                       method && method->getIdentifier() &&
                       method->isStatic() && call->getNumArgs() == 1 &&
                       classify(call->getType()) == ReferenceKind::Snapshot &&
                       (method->getName() == "from_oop" ||
                        method->getName() == "from_value_assumed" ||
                        method->getName() == "from_value_unchecked"))
                        return read(call->getArg(0));
                    if(auto it = results_.find(source); it != results_.end())
                        return it->second;
                    if(value_call_result(source))
                        return EffectProgram::prefix;
                }
                if(auto *member = llvm::dyn_cast<MemberExpr>(source))
                {
                    auto *field =
                        llvm::dyn_cast<FieldDecl>(member->getMemberDecl());
                    auto *owner = local(member->getBase());
                    if(field && owner &&
                       classify(field->getType()) == ReferenceKind::Snapshot)
                    {
                        if(llvm::isa<ParmVarDecl>(owner))
                            return allocate(slots_, Slot{owner, field});
                        if(owner->getType()->isReferenceType() &&
                           owner->getType()
                               ->getPointeeType()
                               .isConstQualified())
                            return EffectProgram::prefix;
                    }
                }
                if(auto *var = local(source);
                   var && llvm::isa<ParmVarDecl>(var) &&
                   classify(var->getType().getNonReferenceType()) ==
                       ReferenceKind::Snapshot)
                    return allocate(slots_, Slot{var, nullptr});
                return EffectProgram::unknown;
            }

            void declare(EffectBlock &block, const VarDecl &var)
            {
                if(!var.hasLocalStorage())
                    return;
                auto *source = var.getInit();
                if(var.getType()->isReferenceType())
                {
                    // A reference into external storage can be read on the
                    // safepoint-free prefix. Aliases of locals stay opaque.
                    if(auto *record = direct_record(var.getType()
                                                        .getNonReferenceType()
                                                        .getUnqualifiedType());
                       record && !local(source))
                        for(auto *field: record->fields())
                            if(classify(field->getType()) ==
                               ReferenceKind::Snapshot)
                                block.operations.push_back(
                                    {EffectOperation::Copy,
                                     allocate(slots_, Slot{&var, field}),
                                     EffectProgram::prefix});
                    return;
                }
                if(classify(var.getType()) == ReferenceKind::Snapshot)
                {
                    block.operations.push_back(
                        {EffectOperation::Copy,
                         allocate(slots_, Slot{&var, nullptr}), read(source)});
                    return;
                }
                auto *record = direct_record(var.getType());
                if(!record || var.getType()->isPointerType())
                    return;
                // A returned record supplies new field values at the call's
                // completion, just as in the diagnostic pass.
                auto *producer =
                    llvm::dyn_cast_or_null<CallExpr>(copy_source(source));
                for_each_field_initializer(
                    *record, semantic_initializers(source),
                    [&](FieldInitializer init) {
                        if(classify(init.field->getType()) !=
                           ReferenceKind::Snapshot)
                            return;
                        auto temp = init.value
                                        ? allocate(temporaries_,
                                                   copy_source(init.value))
                                        : EffectProgram::unknown;
                        if(producer && producer->isPRValue())
                            temp = EffectProgram::fresh;
                        if(!init.value && init.field->hasInClassInitializer() &&
                           init.field->getInClassInitializer()
                               ->isNullPointerConstant(
                                   var.getASTContext(),
                                   Expr::NPC_ValueDependentIsNotNull))
                            temp = EffectProgram::fresh;
                        block.operations.push_back(
                            {EffectOperation::Copy,
                             allocate(slots_, Slot{&var, init.field}), temp});
                    });
            }

            // Returning an alias exposes the same storage whether it is
            // spelled as a reference, an address, or a forwarded pointer.
            void escape(const Expr *source)
            {
                source = copy_source(unwrap_initializer(source));
                if(!source)
                    return;
                if(auto *choice = llvm::dyn_cast<ConditionalOperator>(source))
                {
                    escape(choice->getTrueExpr());
                    escape(choice->getFalseExpr());
                    return;
                }
                if(auto *op = llvm::dyn_cast<UnaryOperator>(source);
                   op && (op->getOpcode() == UO_AddrOf ||
                          op->getOpcode() == UO_Deref))
                    source = op->getSubExpr();
                if(auto slot = resolved_slot(source))
                    program_.escapes.insert(allocate(slots_, *slot));
                for_record_storage(source, [&](Slot slot) {
                    program_.escapes.insert(allocate(slots_, slot));
                });
            }

            bool returns_alias_ = false;
            llvm::DenseMap<const Expr *, unsigned> calls_;
            struct Capture
            {
                StorageId target;
                std::optional<StorageId> field;
                const Expr *argument;
                CallSite site;
            };
            llvm::DenseMap<const Expr *, std::vector<Capture>> captures_;

            void sibling_effects(const Stmt *stmt, ArgumentSnapshot &snapshot)
            {
                if(!stmt)
                    return;
                if(auto *expr = llvm::dyn_cast<Expr>(stmt))
                    if(auto it = calls_.find(expr); it != calls_.end())
                        snapshot.sibling_calls.push_back(it->second);
                if(auto op = assignment(stmt))
                    if(auto slot = resolved_slot(op->target);
                       slot && allocate(slots_, *slot) == snapshot.source)
                        snapshot.source = EffectProgram::unknown;
                for(auto *child: stmt->children())
                    sibling_effects(child, snapshot);
            }

            void capture_arguments(EffectBlock &block, const Expr *expr)
            {
                auto it = captures_.find(expr);
                if(it == captures_.end())
                    return;
                for(const auto &capture: it->second)
                {
                    auto source = capture.field ? *capture.field : read(expr);
                    ArgumentSnapshot snapshot{capture.target, source, {}};
                    auto &site = capture.site;
                    auto *ctor = llvm::dyn_cast<CXXConstructExpr>(site.expr);
                    if(!ctor || !ctor->isListInitialization())
                        for(auto *other:
                            site.args.drop_front(argument_offset(site)))
                            if(other != capture.argument)
                                sibling_effects(other, snapshot);
                    block.operations.push_back({EffectOperation::Copy,
                                                capture.target,
                                                snapshot.source});
                    if(!snapshot.sibling_calls.empty())
                        program_.snapshots.push_back(std::move(snapshot));
                }
            }

            std::optional<ParentMap> parents_;

            void prepare_call(const CallSite &site, const FunctionDecl &fn)
            {
                // Trivial copies preserve reference bindings without invoking
                // a writer. The destination's fields resolve via its
                // initializer.
                if(auto *ctor =
                       llvm::dyn_cast_or_null<CXXConstructorDecl>(site.callee);
                   ctor && ctor->isCopyOrMoveConstructor() && ctor->isTrivial())
                    return;
                // A trivial assignment writes the destination (lowered in
                // collect) and returns it by reference. Only a consumed
                // result can expose that alias outside the assignment.
                if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(site.expr);
                   op && op->getOperator() == OO_Equal && site.callee &&
                   site.callee->isTrivial())
                {
                    if(!parents_)
                        parents_.emplace(fn.getBody());
                    if(parents_->hasParent(op) && !parents_->isConsumedExpr(op))
                        return;
                }
                EffectCall call;
                if(auto it = flow_.calls.find(site.expr);
                   it != flow_.calls.end())
                    call.callee = it->second;
                if(site.callee && site.callee->isNoReturn())
                    return;
                auto prepare = [&](ParameterSlot key, QualType type,
                                   const VarDecl *) {
                    auto *arg = argument(site, key);
                    if(!arg)
                        return;
                    for_outputs(
                        key, type,
                        [&](ParameterSlot path, const FieldDecl *field) {
                            if(auto slot = resolve_storage(arg, field))
                            {
                                auto index = allocate(slots_, *slot);
                                call.bindings.emplace(path, index);
                                call.inputs.emplace(path, index);
                            }
                        });
                    auto input = [&](ParameterSlot key, const Expr *value,
                                     std::optional<StorageId> field =
                                         std::nullopt) {
                        if(type->isReferenceType() ||
                           (key.field && type->isPointerType()))
                        {
                            call.inputs.emplace(key,
                                                field ? *field : read(value));
                            return;
                        }
                        auto target = program_.size++;
                        captures_[copy_source(value)].push_back(
                            {target, field, arg, site});
                        call.inputs.emplace(key, target);
                    };
                    if(key.kind == ParameterSlot::Kind::Argument &&
                       !writable_snapshot_reference(type) &&
                       classify(type.getNonReferenceType()) ==
                           ReferenceKind::Snapshot)
                        input(key, arg);
                    if(auto *record = direct_record(type))
                        for(auto *field: record->fields())
                        {
                            if(classify(field->getType()) !=
                               ReferenceKind::Snapshot)
                                continue;
                            auto path = key.member(field->getFieldIndex());
                            if(call.inputs.contains(path))
                                continue;
                            if(auto slot = resolve_storage(arg, field))
                                input(path, arg, allocate(slots_, *slot));
                            else if(auto init = field_initializer(
                                        semantic_initializers(arg), *field))
                                input(path, init->value);
                            else if(llvm::isa<MemberExpr>(copy_source(arg)))
                                input(path, arg, EffectProgram::prefix);
                        }
                };
                if(site.callee)
                    for_parameters(*site.callee, prepare);
                else if(auto *expr = llvm::dyn_cast<CallExpr>(site.expr))
                    if(auto *ptr =
                           expr->getCallee()->getType()->getAs<PointerType>())
                        if(auto *prototype = ptr->getPointeeType()
                                                 ->getAs<FunctionProtoType>())
                            for(unsigned i = 0; i < prototype->getNumParams();
                                ++i)
                                prepare(i, prototype->getParamType(i), nullptr);
                if(value_call_result(site.expr) && !root_reload(site.expr))
                    call.result = allocate(results_, site.expr);
                if(!call.callee && call.bindings.empty() && !call.result)
                    return;
                calls_[site.expr] = program_.calls.size();
                program_.calls.push_back(std::move(call));
            }

            void collect(EffectBlock &block, const Stmt *stmt)
            {
                if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                    for(auto *d: decl->decls())
                        if(auto *var = llvm::dyn_cast<VarDecl>(d))
                            declare(block, *var);
                if(auto *expr = llvm::dyn_cast<Expr>(stmt))
                    if(auto it = calls_.find(expr); it != calls_.end())
                        block.operations.push_back(
                            {EffectOperation::Call, 0, it->second});
                if(auto *ret = llvm::dyn_cast<ReturnStmt>(stmt);
                   ret && ret->getRetValue())
                {
                    if(program_.result)
                        block.operations.push_back({EffectOperation::Copy,
                                                    *program_.result,
                                                    read(ret->getRetValue())});
                    else if(returns_alias_)
                        escape(ret->getRetValue());
                }
                if(auto op = assignment(stmt))
                    if(auto slot = resolved_slot(op->target))
                        block.operations.push_back({EffectOperation::Copy,
                                                    allocate(slots_, *slot),
                                                    read(op->source)});
                if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
                   op && op->getOperator() == OO_Equal)
                {
                    auto *target = copy_source(op->getArg(0));
                    if(auto *deref = llvm::dyn_cast<UnaryOperator>(target);
                       deref && deref->getOpcode() == UO_Deref)
                        target = deref->getSubExpr();
                    for_record_storage(target, [&](Slot slot) {
                        block.operations.push_back({EffectOperation::Copy,
                                                    allocate(slots_, slot),
                                                    EffectProgram::unknown});
                    });
                }
                if(auto *expr = llvm::dyn_cast<Expr>(stmt))
                    capture_arguments(block, expr);
                if(auto *expr = llvm::dyn_cast<Expr>(stmt);
                   expr && reads_.reads.contains(expr))
                    block.operations.push_back({EffectOperation::Copy,
                                                allocate(temporaries_, expr),
                                                read(expr)});
            }

        public:
            EffectBuilder(const FunctionCFG &flow, EffectProgram &program)
                : flow_(flow), program_(program),
                  unmodeled_(unmodeled_bindings(flow)), reads_(flow)
            {
            }

            void run(const FunctionDecl &fn,
                     const std::vector<std::pair<Slot, ParameterSlot>> &outputs)
            {
                for(auto [slot, param]: outputs)
                    program_.outputs.emplace(param, allocate(slots_, slot));
                for_parameters(fn, [&](ParameterSlot key, QualType type,
                                       const VarDecl *param) {
                    if(param && classify(type.getNonReferenceType()) ==
                                    ReferenceKind::Snapshot)
                        program_.inputs.emplace(
                            key, allocate(slots_, Slot{param, nullptr}));
                    if(auto *record = direct_record(type))
                        for(auto *field: record->fields())
                            if(classify(field->getType()) ==
                               ReferenceKind::Snapshot)
                                program_.inputs.emplace(
                                    key.member(field->getFieldIndex()),
                                    allocate(slots_, Slot{param, field}));
                });
                if(classify(fn.getReturnType()) == ReferenceKind::Snapshot &&
                   !fn.getReturnType()->isReferenceType())
                    program_.result = program_.size++;
                returns_alias_ = fn.getReturnType()->isReferenceType() ||
                                 fn.getReturnType()->isPointerType();
                // Index uses before emitting copies. CFG block traversal need
                // not visit an argument and its call in evaluation order.
                for(auto *block: flow_.reachable)
                    for(const auto &element: *block)
                        if(auto *stmt = flow_.statement(element))
                            if(auto site = call_site(stmt))
                                prepare_call(*site, fn);
                program_.entry = flow_.cfg->getEntry().getBlockID();
                program_.exit = flow_.cfg->getExit().getBlockID();
                program_.blocks.resize(flow_.cfg->getNumBlockIDs());
                for(auto *block: flow_.reachable)
                {
                    auto &dest = program_.blocks[block->getBlockID()];
                    for(const auto &element: *block)
                    {
                        if(auto init = element.getAs<CFGInitializer>())
                        {
                            auto *member = init->getInitializer();
                            if(member->isMemberInitializer() &&
                               member->getMember()
                                   ->getType()
                                   ->isReferenceType() &&
                               !member->getMember()
                                    ->getType()
                                    ->getPointeeType()
                                    .isConstQualified())
                                escape(member->getInit());
                        }
                        if(auto *stmt = flow_.statement(element))
                            collect(dest, stmt);
                    }
                    if(!block->hasNoReturnElement())
                        for(const CFGBlock *succ: block->succs())
                            if(succ)
                                dest.successors.push_back(succ->getBlockID());
                }
                for(auto [slot, index]: slots_)
                    if(unmodeled_.contains(slot))
                        program_.escapes.insert(index);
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

            // Copy diagnostic witnesses from the original arguments before
            // updating any destination. A non-safepointing write must never
            // become the reported cause of a stale snapshot.
            void transfer_writes(const CallSite &site, FunctionId id,
                                 State &state)
            {
                auto location =
                    [&](ParameterSlot param) -> std::optional<Slot> {
                    auto *arg = argument(site, param);
                    if(!arg)
                        return std::nullopt;
                    if(!param.field)
                        return resolved_slot(arg);
                    auto type = param.kind == ParameterSlot::Kind::Receiver
                                    ? llvm::cast<CXXMethodDecl>(site.callee)
                                          ->getThisType()
                                    : site.callee->getParamDecl(param.parameter)
                                          ->getType();
                    if(auto *record = direct_record(type))
                        for(auto *field: record->fields())
                            if(field->getFieldIndex() == *param.field)
                                return resolve_storage(arg, field);
                    return std::nullopt;
                };
                const auto &effects = analysis_.effects(id);
                llvm::DenseMap<Slot, const Expr *> writes;
                for(const auto &[param, effect]: effects.parameters)
                {
                    if(!effect.may_write || effect.may_escape ||
                       !argument(site, param))
                        continue;
                    auto target = location(param);
                    const auto &value = effects.outputs.at(param);
                    if(!target || value.unknown)
                        continue;
                    const Expr *cause = nullptr;
                    for(auto input: value.dependencies)
                    {
                        if(!argument(site, input))
                            continue;
                        if(auto slot = location(input))
                            cause = slot->second
                                        ? state.fields.lookup(*slot)
                                        : state.locals.lookup(slot->first);
                        else
                            cause = witness(state, argument(site, input));
                        if(cause)
                            break;
                    }
                    if(cause)
                        writes[*target] = cause;
                }
                for(auto [slot, cause]: writes)
                {
                    if(slot.second)
                        state.fields[slot] = cause;
                    else
                        state.locals[slot.first] = cause;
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
                        if(auto writer = flow_.writers.find(call);
                           writer != flow_.writers.end())
                            transfer_writes(*site, writer->second, state);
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
                        auto slot = resolved_slot(op->target);
                        if(!slot)
                            slot = field_slot(op->target);
                        if(slot && slot->first && slot->second)
                            store_field(state, *slot, op->source);
                        else
                            store_snapshot(
                                state, slot ? slot->first : local(op->target),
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

    void collect_effects(clang::FunctionDecl &function, FunctionId id,
                         const FunctionCFG &flow, CallGraph &graph)
    {
        std::vector<std::pair<Slot, ParameterSlot>> outputs;
        for_parameters(function, [&](ParameterSlot key, QualType type,
                                     const VarDecl *var) {
            for_outputs(key, type,
                        [&](ParameterSlot path, const FieldDecl *field) {
                            outputs.emplace_back(Slot{var, field}, path);
                        });
        });
        if(!outputs.empty() ||
           classify(function.getReturnType()) == ReferenceKind::Snapshot)
            EffectBuilder(flow, graph.program(id)).run(function, outputs);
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
