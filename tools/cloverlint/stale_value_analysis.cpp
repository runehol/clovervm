#include "stale_value_analysis.h"

#include "clover_types.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"

#include <clang-tidy/utils/DeclRefExprUtils.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTLambda.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/Analysis/Analyses/ExprMutationAnalyzer.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SetOperations.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/raw_ostream.h>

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
            llvm::DenseSet<const VarDecl *> stable;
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
            // Unlike a stale witness, stability needs proof on every path.
            auto count = input.stable.size();
            llvm::set_intersect(input.stable, incoming.stable);
            changed |= count != input.stable.size();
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
            if(auto *tmp = llvm::dyn_cast<MaterializeTemporaryExpr>(expr))
                return copy_source(tmp->getSubExpr());
            if(auto *cast = llvm::dyn_cast<ExplicitCastExpr>(expr);
               cast && (cast->getCastKind() == CK_ConstructorConversion ||
                        cast->getCastKind() == CK_NoOp))
                return copy_source(cast->getSubExpr());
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

        using Slot = FieldSlot;
        std::optional<Slot> resolved_slot(const Expr *expr, unsigned depth = 0);

        std::optional<Slot> local_slot(const Expr *expr)
        {
            if(auto slot = resolved_slot(expr))
                return slot;
            // Direct fields of non-aggregate locals are tracked too.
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

        const Expr *witness(const State &state, const Expr *source,
                            const Expr *previous = nullptr)
        {
            if(!source)
                return nullptr;
            if(auto slot = local_slot(source))
            {
                if(slot->second)
                {
                    auto it = state.fields.find(*slot);
                    return it == state.fields.end() ? previous : it->second;
                }
                auto it = state.locals.find(slot->first);
                return it == state.locals.end() ? previous : it->second;
            }
            source = copy_source(source);
            if(llvm::isa<CXXThisExpr>(source))
                return state.stale_this;
            if(auto *var = local(source); var && state.locals.contains(var))
                return state.locals.lookup(var);
            // Newly produced values (including root reloads) start fresh.
            // An untracked storage read cannot prove a stale slot repaired.
            return source->isPRValue() ? nullptr : previous;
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

        struct AggregateInitializers
        {
            const CXXRecordDecl *record;
            llvm::ArrayRef<Expr *> values;
        };

        // Keep an empty aggregate distinct from an unmodeled expression.
        std::optional<AggregateInitializers>
        aggregate_initializers(const Stmt *stmt)
        {
            const Expr *expr;
            llvm::ArrayRef<Expr *> values;
            if(auto *list = llvm::dyn_cast_or_null<InitListExpr>(stmt))
            {
                if(auto *semantic = list->getSemanticForm())
                    list = semantic;
                expr = list;
                values = list->inits();
            }
            else if(auto *list =
                        llvm::dyn_cast_or_null<CXXParenListInitExpr>(stmt))
            {
                expr = list;
                values = list->getInitExprs();
            }
            else
                return std::nullopt;

            auto *record = expr->getType().isNull()
                               ? nullptr
                               : expr->getType()->getAsCXXRecordDecl();
            if(!record || record->isUnion() || !record->hasDefinition())
                return std::nullopt;
            return AggregateInitializers{record->getDefinition(), values};
        }

        std::optional<AggregateInitializers>
        semantic_initializers(const Expr *expr)
        {
            return aggregate_initializers(
                copy_source(unwrap_initializer(expr)));
        }

        struct FieldInitializer
        {
            const FieldDecl *field;
            const Expr *value;
            unsigned index;
        };

        template <typename Visit>
        void for_each_field_initializer(
            const RecordDecl &record,
            const std::optional<AggregateInitializers> &list,
            const Visit &visit)
        {
            auto *cxx = llvm::dyn_cast<CXXRecordDecl>(&record);
            unsigned index = cxx ? cxx->getNumBases() : 0;
            for(auto *field: record.fields())
            {
                if(field->isUnnamedBitField())
                    continue;
                visit(FieldInitializer{field,
                                       list && index < list->values.size()
                                           ? list->values[index]
                                           : nullptr,
                                       index});
                ++index;
            }
        }

        // Keep the evaluated value until the destination consumes it. Later
        // clauses may change its source or cross a safepoint on another block.
        struct InitializerReads
        {
            llvm::DenseSet<const Expr *> reads;

            void collect(const Expr *source)
            {
                auto list = semantic_initializers(source);
                if(!list)
                    return;
                for_each_field_initializer(
                    *list->record, list, [&](FieldInitializer init) {
                        if(init.value && classify(init.field->getType()) ==
                                             ReferenceKind::Snapshot)
                            reads.insert(copy_source(init.value));
                    });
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

        void store_field(State &state, FieldSlot slot, const Expr *source,
                         const Expr *previous = nullptr)
        {
            if(slot.second->getType()->isPointerType() && source &&
               source->isNullPointerConstant(slot.first->getASTContext(),
                                             Expr::NPC_ValueDependentIsNotNull))
                state.fields.erase(slot);
            else
                state.fields[slot] = witness(state, source, previous);
        }

        // Local references name the same record on either side of a copy.
        const VarDecl *local_record(const Expr *expr)
        {
            auto *var = local(expr);
            for(unsigned depth = 0; var && depth < 8; ++depth)
            {
                if(!var->hasLocalStorage())
                    break;
                if(!var->getType()->isReferenceType())
                    return var->getType()->isRecordType() ? var : nullptr;
                var = local(var->getInit());
            }
            return nullptr;
        }

        enum class StoreKind
        {
            Initialize,
            Assign
        };

        void store_fields(State &state, const VarDecl *target,
                          const Expr *source, StoreKind kind)
        {
            auto *record = target->getType()->getAsCXXRecordDecl();
            if(!record || !record->hasDefinition() || record->isUnion())
                return;
            // A direct record copy preserves each field's witness. For a
            // new aggregate, Clang lists base initializers before fields.
            auto *from = local_record(source);
            const bool copying =
                from && from->getType()->getAsCXXRecordDecl() == record;
            auto list = semantic_initializers(source);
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
                    else if(kind == StoreKind::Assign && !list)
                    {
                        // An unknown record may populate an empty slot, but
                        // cannot prove that a stale field was repaired.
                        state.fields.try_emplace(dest, nullptr);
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

        std::optional<FieldInitializer>
        field_initializer(const std::optional<AggregateInitializers> &list,
                          const FieldDecl &field)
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

        // Only these slots survive a safepointing call with their incoming
        // validity. Each contract covers every return, including errors.
        enum class Preserves
        {
            Frame,
            Operands,
            FrameFields,
            CallbackFields
        };
        struct Contract
        {
            llvm::StringLiteral function;
            unsigned arity;
            Preserves slots;
        };
        constexpr Contract contracts[] = {
            {"cl::with_interpreter_reentry", 6, Preserves::Frame},
            {"cl::call_special_method_with_reentry", 7, Preserves::Frame},
            {"cl::resolve_call_with_reentry", 6, Preserves::Frame},
            {"cl::invoke_descriptor_mutation", 7, Preserves::Frame},
            {"cl::enter_expanded_call", 6, Preserves::Frame},
            {"cl::enter_exact_property_fget", 8, Preserves::Frame},
            {"cl::enter_generic_call<cl::Bytecode::CallPositional>", 6,
             Preserves::Frame},
            {"cl::enter_generic_call<cl::Bytecode::CallMethodPositional>", 6,
             Preserves::Frame},
            {"cl::enter_generic_call<cl::Bytecode::CallKeyword>", 6,
             Preserves::Frame},
            {"cl::enter_generic_call<cl::Bytecode::CallMethodKeyword>", 6,
             Preserves::Frame},
            {"cl::dispatch_cached_direct_binary_operator", 11,
             Preserves::Frame},
            {"cl::dispatch_cached_direct_ternary_operator", 12,
             Preserves::Frame},
            {"cl::dispatch_cached_reflectable_binary_operator", 12,
             Preserves::Frame},
            {"cl::dispatch_cached_reflectable_ternary_operator", 13,
             Preserves::Frame},
            {"cl::dispatch_cached_membership_operator", 10, Preserves::Frame},
            {"cl::dispatch_cached_unary_operator", 10, Preserves::Frame},
            {"cl::dispatch_binary_operator_from_continuation", 8,
             Preserves::Frame},
            {"cl::dispatch_ternary_operator_from_continuation", 8,
             Preserves::Frame},
            {"cl::run_generic_operator_step", 9, Preserves::Operands},
            {"cl::walk_operator_table", 8, Preserves::FrameFields},
            {"cl::walk_operator_table_impl", 8, Preserves::CallbackFields},
        };

        bool matches_slot(llvm::StringRef name, QualType type)
        {
            auto *record = type->isPointerType()
                               ? type->getPointeeType()->getAsCXXRecordDecl()
                               : type->getAsCXXRecordDecl();
            if(!record)
                return false;
            if(name == "code_object" || name == "code")
                return type->isPointerType() &&
                       record->getQualifiedNameAsString() == "cl::CodeObject";
            return !type->isPointerType() &&
                   record->getQualifiedNameAsString() == "cl::Value";
        }

        using PreservedSlots = llvm::SmallVector<Slot, 3>;
        PreservedSlots preserved_slots(const CallSite &site)
        {
            auto *fn = site.callee;
            if(!fn || llvm::isa<CXXMethodDecl>(fn))
                return {};
            auto name = fn->getQualifiedNameAsString();
            if(name == "cl::enter_generic_call")
            {
                name.clear();
                llvm::raw_string_ostream out(name);
                fn->getNameForDiagnostic(
                    out, fn->getASTContext().getPrintingPolicy(), true);
            }
            auto *contract = llvm::find_if(contracts, [&](const Contract &c) {
                return c.function == name && c.arity == fn->getNumParams();
            });
            if(contract == std::end(contracts))
                return {};
            // The contract key must identify just one declaration family.
            unsigned matches = 0;
            for(auto *decl: fn->getDeclContext()->lookup(fn->getDeclName()))
            {
                auto *candidate = llvm::dyn_cast<FunctionDecl>(decl);
                if(auto *tmpl = llvm::dyn_cast<FunctionTemplateDecl>(decl))
                    candidate = tmpl->getTemplatedDecl();
                if(candidate && candidate->getNumParams() == contract->arity)
                    ++matches;
            }
            if(matches != 1)
                return {};
            PreservedSlots result;
            for(unsigned i = 0; i < fn->getNumParams() && i < site.args.size();
                ++i)
            {
                auto *param = fn->getParamDecl(i);
                auto type = param->getType();
                auto key = param->getName();
                auto *arg = site.args[i];
                if(snapshot_reference(param))
                {
                    auto group = contract->slots;
                    bool selected =
                        (group == Preserves::Frame &&
                         (key == "accumulator" || key == "code_object")) ||
                        (group == Preserves::Operands &&
                         (key == "operand0" || key == "operand1" ||
                          key == "operand2"));
                    if(selected && matches_slot(key, type->getPointeeType()))
                        if(auto slot = resolved_slot(arg))
                            result.push_back(*slot);
                    continue;
                }
                auto *record = direct_record(type);
                if(!record)
                    continue;
                bool frame = contract->slots == Preserves::FrameFields &&
                             key == "frame" && type->isRecordType() &&
                             record->getQualifiedNameAsString() ==
                                 "cl::OperatorCallbackFrame";
                bool callbacks = contract->slots == Preserves::CallbackFields &&
                                 key == "callbacks" && type->isPointerType() &&
                                 record->getQualifiedNameAsString() ==
                                     "cl::OperatorWalkCallbacks";
                if(!frame && !callbacks)
                    continue;
                for(auto *field: record->fields())
                    if((field->getName() == "code" ||
                        field->getName() == "accumulator") &&
                       matches_slot(field->getName(),
                                    field->getType().getNonReferenceType()) &&
                       (frame ? writable_snapshot_reference(field->getType())
                              : classify(field->getType()) ==
                                    ReferenceKind::Snapshot))
                        if(auto slot = record_slot(arg, field, 0))
                            result.push_back(*slot);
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

        bool writes_local(const Stmt *stmt, const VarDecl *var);

        bool stable_result(const State &state, const Expr *expr,
                           const Expr *call_context = nullptr)
        {
            expr = copy_source(expr);
            if(!expr)
                return false;
            if(classify(expr->getType()) == ReferenceKind::Immediate)
                return true;
            if(auto *var = local(expr))
                return state.stable.contains(var) &&
                       !writes_local(call_context, var);
            if(auto *choice = llvm::dyn_cast<ConditionalOperator>(expr))
                return stable_result(state, choice->getTrueExpr(),
                                     call_context) &&
                       stable_result(state, choice->getFalseExpr(),
                                     call_context);
            auto *call = llvm::dyn_cast<CallExpr>(expr);
            if(!call)
                return false;
            if(has_stable_result(call))
                return true;
            if(auto *source = identity_source(call))
                return stable_result(state, source, call_context);
            // Accept a single direct factory return, never a wrapper name.
            auto *fn = call->getDirectCallee();
            if(!fn || llvm::isa<CXXMethodDecl>(fn) || !fn->hasBody())
                return false;
            auto *body = llvm::dyn_cast_or_null<CompoundStmt>(fn->getBody());
            if(!body || body->size() != 1)
                return false;
            auto *ret = llvm::dyn_cast<ReturnStmt>(body->body_front());
            auto *inner = ret ? llvm::dyn_cast_or_null<CallExpr>(
                                    copy_source(ret->getRetValue()))
                              : nullptr;
            return inner && has_stable_result(inner);
        }

        bool snapshot(const State &state, const Expr *expr, const Expr *call)
        {
            if(stable_result(state, expr, call))
                return false;
            if(is_snapshot_expression(expr))
                return true;
            if(expr->getType()->isPointerType() && pointee(state, expr))
                return true;
            return expr->isGLValue() && storage(state, expr).has_value();
        }

        // Check only candidates with a stable source, once per function.
        class StableUses
        {
            const FunctionDecl &fn;
            llvm::DenseSet<const Expr *> handled;
            llvm::DenseMap<const VarDecl *, bool> cache;

            // Check the child position, since a condition may consume the
            // assignment result and a case label may also contain expressions.
            static bool is_statement_position(const Stmt *parent,
                                              const Stmt *stmt)
            {
                if(auto *branch = llvm::dyn_cast<IfStmt>(parent))
                    return branch->getThen() == stmt ||
                           branch->getElse() == stmt;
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
                auto reads =
                    refs::constReferenceDeclRefExprs(var, body, ctx, 0);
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
                    auto *lambda = owners.size() == 1
                                       ? owners[0].get<LambdaExpr>()
                                       : nullptr;
                    if(!lambda || !refs::isOnlyUsedAsConst(
                                      *alias, *lambda->getBody(), ctx, 0))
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
                    auto *var =
                        llvm::dyn_cast<VarDecl>(capture.getCapturedVar());
                    if(!var || var->isInitCapture() ||
                       classify(var->getType()) != ReferenceKind::Snapshot)
                        continue;
                    for(auto *ref: refs::allDeclRefExprs(
                            *var, *lambda.getBody(), fn.getASTContext()))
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

        void store_snapshot(State &state, const VarDecl *target,
                            const Expr *source, StoreKind store,
                            StableUses &uses, const Expr *previous = nullptr)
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
                    store_fields(state, target, source, store);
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

            if(!target->getType()->isReferenceType() &&
               stable_result(state, source) && uses.allows(target))
            {
                state.stable.insert(target);
                state.locals[target] = nullptr;
                return;
            }
            state.stable.erase(target);
            if(type->isPointerType() &&
               (!source || source->isNullPointerConstant(
                               target->getASTContext(),
                               Expr::NPC_ValueDependentIsNotNull)))
            {
                state.locals.erase(target);
                return;
            }

            state.locals[target] = witness(state, source, previous);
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

            if(llvm::isa<MemberExpr>(target->IgnoreParenImpCasts()) &&
               local_slot(target))
                return Assignment{target->IgnoreParenImpCasts(), source};

            // Writing through a reference uses its address, never rebinds it.
            auto *ref = variable(target);
            if(!ref || (ref->getDecl()->getType()->isReferenceType() &&
                        !snapshot_reference(local(ref)) && !local_record(ref)))
                return std::nullopt;
            return Assignment{ref, source};
        }

        // The state at a call already includes assignments in its arguments.
        // A sibling may have read the old value before those assignments.
        bool writes_local(const Stmt *stmt, const VarDecl *var)
        {
            if(!stmt)
                return false;
            if(auto op = assignment(stmt); op && local(op->target) == var)
                return true;
            return llvm::any_of(stmt->children(), [&](const Stmt *child) {
                return writes_local(child, var);
            });
        }

        class FunctionCheck
        {
            const FunctionCFG &flow_;
            InitializerReads reads_;
            const CallGraph &graph_;
            const SafepointAnalysis &analysis_;
            DiagnosticsEngine &diagnostics_;
            llvm::DenseSet<const Expr *> writes_;
            llvm::DenseSet<unsigned> reported_;
            StableUses uses_;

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
                       snapshot(state, op->getSubExpr(), call))
                        receiver = op->getSubExpr();
                }

                for(auto *arg: args)
                {
                    auto *cause = effect(flow_, arg);
                    if(!cause)
                        continue;
                    if(receiver && snapshot(state, receiver, call))
                        warn(receiver, cause,
                             "receiver evaluated before a safepointing "
                             "argument");
                    for(auto *other: args)
                    {
                        if(ordered && other == arg)
                            break;
                        if(other != arg && snapshot(state, other, call))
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
                                store_snapshot(state, var, var->getInit(),
                                               StoreKind::Initialize, uses_);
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
                        auto slot = local_slot(member);
                        if(!slot || !slot->first)
                            continue;
                        if(auto *cause = witness(state, member))
                        {
                            auto name = slot->first->getNameAsString();
                            if(slot->second)
                                warn(member, cause,
                                     "managed field '" + name + "." +
                                         slot->second->getNameAsString() + "'");
                            else
                                warn(member, cause,
                                     (member->getType()->isPointerType()
                                          ? "heap pointer '"
                                          : "managed value '") +
                                         name + "'");
                        }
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
                            auto preserved = preserved_slots(*site);
                            for(auto &[var, cause]: state.locals)
                                if(!cause && !state.stable.contains(var) &&
                                   llvm::count(preserved, Slot{var, nullptr}) !=
                                       1)
                                    cause = call;
                            for(auto &[field, cause]: state.fields)
                                if(!cause && llvm::count(preserved, field) != 1)
                                    cause = call;
                        }
                    }
                    if(auto op = assignment(stmt))
                    {
                        auto slot = local_slot(op->target);
                        // Only assignments have a previous witness. A
                        // declaration in a loop creates a new local on every
                        // iteration.
                        if(slot && slot->first && slot->second)
                            store_field(state, *slot, op->source,
                                        state.fields.lookup(*slot));
                        else
                        {
                            auto *target =
                                slot ? slot->first : local(op->target);
                            if(auto *owner = local_record(op->target))
                                target = owner;
                            store_snapshot(state, target, op->source,
                                           StoreKind::Assign, uses_,
                                           state.locals.lookup(target));
                        }
                    }
                }
            }

        public:
            FunctionCheck(const FunctionDecl &fn, const FunctionCFG &flow,
                          const CallGraph &graph,
                          const SafepointAnalysis &analysis,
                          DiagnosticsEngine &diagnostics)
                : flow_(flow), graph_(graph), analysis_(analysis),
                  diagnostics_(diagnostics), uses_(fn)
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
                            if(auto *lambda = llvm::dyn_cast<LambdaExpr>(stmt))
                                uses_.record_copies(*lambda);
                            else if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                            {
                                for(auto *d: decl->decls())
                                    if(auto *var = llvm::dyn_cast<VarDecl>(d))
                                    {
                                        reads_.collect(var->getInit());
                                        uses_.record_binding(var);
                                    }
                            }
                            else if(auto op = assignment(stmt))
                            {
                                writes_.insert(op->target);
                                uses_.record_assignment(stmt, op->target);
                                reads_.collect(op->source);
                            }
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
                        store_fields(entry, param, nullptr,
                                     StoreKind::Initialize);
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

    void check_function(clang::FunctionDecl &function, const FunctionCFG &flow,
                        const CallGraph &graph,
                        const SafepointAnalysis &analysis)
    {
        auto &context = function.getASTContext();
        FunctionCheck(function, flow, graph, analysis, context.getDiagnostics())
            .run(function);
    }
}  // namespace cloverlint
