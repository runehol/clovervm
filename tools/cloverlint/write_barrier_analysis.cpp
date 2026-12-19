#include "write_barrier_analysis.h"
#include "clover_types.h"
#include "pointer_provenance.h"
#include "stable_uses.h"

#include <bitset>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/PrettyPrinter.h>
#include <clang/Basic/Builtins.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/Support/raw_ostream.h>
#include <optional>
#include <string>

namespace cloverlint
{
    namespace
    {
        using namespace clang;

        bool slot(QualType type)
        {
            auto *record = type->getAsCXXRecordDecl();
            if(!record || !record->getIdentifier())
                return false;
            auto name = record->getName();
            return (name == "Member" || name == "MemberHeapPtr") &&
                   (record->getQualifiedNameAsString() == "cl::Member" ||
                    record->getQualifiedNameAsString() == "cl::MemberHeapPtr");
        }

        const CXXRecordDecl *payload(QualType type)
        {
            if(type->isPointerType())
                return type->getPointeeType()->getAsCXXRecordDecl();
            auto *record = type->getAsCXXRecordDecl();
            auto *spec =
                llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(record);
            if(spec && spec->getQualifiedNameAsString() == "cl::TValue")
                return spec->getTemplateArgs()[0]
                    .getAsType()
                    ->getAsCXXRecordDecl();
            return record;
        }

        // The contract is expressed by constexpr members. Inspect the concrete
        // type, including inherited placement policy, without running VM code.
        const Expr *property(const CXXRecordDecl *record, llvm::StringRef name)
        {
            if(!record || !record->hasDefinition())
                return nullptr;
            record = record->getDefinition();
            auto &ctx = record->getASTContext();
            for(auto *decl: record->lookup(&ctx.Idents.get(name)))
                if(auto *var = llvm::dyn_cast<VarDecl>(decl);
                   var && var->isConstexpr())
                    return var->getInit();
            for(const auto &base: record->bases())
                if(auto *value =
                       property(base.getType()->getAsCXXRecordDecl(), name))
                    return value;
            return nullptr;
        }

        enum class Placement
        {
            Nursery,
            Stable,
            Either
        };

        Placement placement(const CXXRecordDecl *record)
        {
            auto *expr = property(record, "mobility");
            auto *ref =
                expr ? llvm::dyn_cast<DeclRefExpr>(expr->IgnoreParenImpCasts())
                     : nullptr;
            if(ref && llvm::isa<EnumConstantDecl>(ref->getDecl()))
            {
                auto name = ref->getDecl()->getQualifiedNameAsString();
                if(name == "cl::Mobility::Stable")
                    return Placement::Stable;
                // Today's ThreadState routes movable objects to the nursery.
                if(name == "cl::Mobility::Movable")
                    return Placement::Nursery;
            }
            return Placement::Either;
        }

        using Generations = std::bitset<4>;
        constexpr Generations immediate{1}, young{2}, old{4}, remembered{8};
        const Generations unknown = immediate | young | old | remembered;

        Generations fresh(const CXXRecordDecl *record)
        {
            if(!record || !record->hasDefinition() || !is_heap_object(record))
                return young | old | remembered;
            auto where = placement(record);
            if(where == Placement::Nursery)
                return young;
            Generations stable = remembered;
            if(auto *trait =
                   property(record, "may_initialize_young_references"))
            {
                bool value;
                if(!trait->EvaluateAsBooleanCondition(value,
                                                      record->getASTContext()))
                    stable |= old;
                else if(!value)
                    stable = old;
            }
            return where == Placement::Stable ? stable : stable | young;
        }

        bool allocation(const FunctionDecl *fn)
        {
            if(!fn || !fn->getIdentifier() ||
               !fn->getTemplateSpecializationArgs())
                return false;
            auto name = fn->getName();
            if(name != "make_internal_raw" && name != "make_internal_value" &&
               name != "make_object_raw" && name != "make_object_value" &&
               name != "make_object_raw_with_initial_shape" &&
               name != "make_object_value_with_initial_shape")
                return false;
            if(auto *method = llvm::dyn_cast<CXXMethodDecl>(fn))
                return method->getParent()->getQualifiedNameAsString() ==
                       "cl::ThreadState";
            return (name == "make_internal_raw" ||
                    name == "make_object_value") &&
                   fn->getQualifiedNameAsString() == "cl::" + name.str();
        }

        enum class BarrierEffect
        {
            Owner,
            Pair
        };

        struct BarrierContract
        {
            BarrierEffect effect;
            unsigned owner;
            std::optional<unsigned> child;
        };

        bool tagged_child(QualType type)
        {
            auto *record = type->getAsCXXRecordDecl();
            return record &&
                   (classify(type) != ReferenceKind::Untracked ||
                    record->getQualifiedNameAsString() == "cl::Optional");
        }

        // The final three parameters always describe the object containing
        // the field, the member pointer and the converted child. Only the
        // four-argument form uses the heap owner as the field's container.
        bool matches_store(const FunctionDecl *fn,
                           const TemplateArgumentList &args)
        {
            if(args.size() != 3 ||
               args.get(1).getKind() != TemplateArgument::Type ||
               args.get(2).getKind() != TemplateArgument::Type)
                return false;
            auto &ctx = fn->getASTContext();
            auto container = args.get(1).getAsType();
            auto *record = container->getAsCXXRecordDecl();
            unsigned index = fn->getNumParams() - 3;
            auto *field = fn->getParamDecl(index + 1)
                              ->getType()
                              ->getAs<MemberPointerType>();
            if(!field || !record || (index == 1 && !is_heap_object(record)) ||
               !ctx.hasSameType(fn->getParamDecl(index)->getType(),
                                ctx.getPointerType(container)) ||
               record->getCanonicalDecl() !=
                   field->getMostRecentCXXRecordDecl()->getCanonicalDecl())
                return false;
            auto member = field->getPointeeType();
            auto *spec =
                llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(
                    member->getAsCXXRecordDecl());
            auto payload = args.get(2).getAsType();
            if(!spec || !slot(member) || member.hasQualifiers() ||
               spec->getTemplateArgs().size() != 1 ||
               spec->getTemplateArgs()[0].getKind() != TemplateArgument::Type ||
               !ctx.hasSameType(spec->getTemplateArgs()[0].getAsType(),
                                payload))
                return false;
            auto child = fn->getParamDecl(index + 2)->getType();
            if(spec->getName() == "MemberHeapPtr")
                return is_heap_object(payload->getAsCXXRecordDecl()) &&
                       ctx.hasSameType(child, ctx.getPointerType(payload));
            return tagged_child(payload) && ctx.hasSameType(child, payload);
        }

        std::optional<BarrierContract> barrier_contract(const CallExpr *call)
        {
            auto *fn = call->getDirectCallee();
            if(!fn || !fn->getIdentifier() ||
               (fn->getName() != "ensure_write_barrier" &&
                fn->getName() != "barrier_store") ||
               fn->getNumParams() < 2 || fn->isVariadic() ||
               !fn->getReturnType()->isVoidType())
                return std::nullopt;
            auto pointer_to = [&](unsigned index, llvm::StringRef name) {
                auto type = fn->getParamDecl(index)->getType();
                if(!type->isPointerType())
                    return false;
                auto pointee = type->getPointeeType();
                auto *record = pointee->getAsCXXRecordDecl();
                return record && !pointee.hasQualifiers() &&
                       record->getQualifiedNameAsString() == name;
            };
            if(!pointer_to(0, "cl::ThreadState"))
                return std::nullopt;
            auto name = fn->getQualifiedNameAsString();
            auto *args = fn->getTemplateSpecializationArgs();
            unsigned child;
            if(name == "cl::barrier_store")
            {
                if(fn->getNumParams() != 4 &&
                   !(fn->getNumParams() == 5 &&
                     pointer_to(1, "cl::HeapObject")))
                    return std::nullopt;
                if(!args || !matches_store(fn, *args))
                    return std::nullopt;
                child = fn->getNumParams() - 1;
            }
            else if(name == "cl::ensure_write_barrier" &&
                    pointer_to(1, "cl::HeapObject"))
            {
                if(fn->getNumParams() == 2 &&
                   fn->getTemplatedKind() == FunctionDecl::TK_NonTemplate)
                    return BarrierContract{BarrierEffect::Owner, 1,
                                           std::nullopt};
                if(fn->getNumParams() != 3 || !args || args->size() == 0)
                    return std::nullopt;
                auto type = fn->getParamDecl(2)->getType();
                if(args->size() == 1)
                {
                    if(!pointer_to(2, "cl::HeapObject"))
                        return std::nullopt;
                }
                else if(args->size() != 2 ||
                        args->get(1).getKind() != TemplateArgument::Type ||
                        !fn->getASTContext().hasSameType(
                            type, args->get(1).getAsType()) ||
                        !tagged_child(type))
                    return std::nullopt;
                child = 2;
            }
            else
                return std::nullopt;

            // Read the strategy by name, independent of enum ordinals.
            const auto &arg = args->get(0);
            if(arg.getKind() != TemplateArgument::Integral)
                return std::nullopt;
            auto *strategy = arg.getIntegralType()->getAsEnumDecl();
            if(strategy &&
               strategy->getQualifiedNameAsString() == "cl::BarrierStrategy")
                for(auto *item: strategy->enumerators())
                    if(item->getInitVal() == arg.getAsIntegral())
                    {
                        if(item->getName() == "OwnerOnly")
                            return BarrierContract{BarrierEffect::Owner, 1,
                                                   child};
                        if(item->getName() == "OwnerFirst" ||
                           item->getName() == "ChildFirst")
                            return BarrierContract{BarrierEffect::Pair, 1,
                                                   child};
                    }
            return std::nullopt;
        }

        using Binding = const VarDecl *;
        using Pair = std::pair<Binding, Binding>;

        // Track addresses into traced spans separately from the value in a
        // slot. A known span with an unknown owner must still be checked.
        struct StorageOrigin
        {
            std::optional<Binding> owner;
        };

        bool traced_array(const FieldDecl *field)
        {
            auto *array =
                field->getASTContext().getAsArrayType(field->getType());
            if(!array ||
               classify(array->getElementType()) != ReferenceKind::Snapshot)
                return false;
            auto *record = llvm::dyn_cast<CXXRecordDecl>(field->getParent());
            if(!record || !is_heap_object(record))
                return false;
            auto *kind = property(record, "native_reference_kind");
            auto *ref =
                kind ? llvm::dyn_cast<DeclRefExpr>(kind->IgnoreParenImpCasts())
                     : nullptr;
            if(!ref)
                return false;
            auto name = ref->getDecl()->getQualifiedNameAsString();
            return name == "cl::ReferenceKind::DynamicSmiSpan" ||
                   name == "cl::ReferenceKind::DynamicPropertyCountSpan";
        }

        bool vm_array(const CXXRecordDecl *record)
        {
            auto name = record->getQualifiedNameAsString();
            return name == "cl::ValueArray" ||
                   name == "cl::WeakValidityCellArray" ||
                   name == "cl::RawArray";
        }

        struct Fact
        {
            Generations possible = unknown;
            const Expr *lost_at = nullptr;
        };

        // Missing bindings have no proof. At joins only bindings present on
        // every incoming path survive, with the union of their possibilities.
        struct State
        {
            // The implicit receiver has no VarDecl. Give it the same join
            // and safepoint rules as every other local binding.
            static constexpr Binding receiver = nullptr;
            llvm::DenseMap<Binding, Fact> locals;
            llvm::DenseMap<Binding, StorageOrigin> spans;
            llvm::DenseSet<Pair> safe_pairs;

            void remember(Binding owner, Fact fact, BarrierEffect effect)
            {
                if((fact.possible & old).any())
                {
                    fact.possible |= remembered;
                    if(effect == BarrierEffect::Owner)
                        fact.possible &= ~old;
                }
                if(effect == BarrierEffect::Owner)
                    fact.lost_at = nullptr;
                locals[owner] = fact;
            }

            void safepoint(const Expr *call)
            {
                safe_pairs.clear();
                for(auto &[var, fact]: locals)
                {
                    auto &states = fact.possible;
                    if((states & (young | old | remembered)).none())
                        continue;
                    if((states & old).none())
                        fact.lost_at = call;
                    states |= old | remembered;
                }
            }
        };

        bool merge(State &input, const State &incoming)
        {
            bool changed = input.safe_pairs.remove_if(
                [&](Pair pair) { return !incoming.safe_pairs.contains(pair); });
            // A possible traced destination survives the join. Retain
            // an owner proof only if the traced paths agree on its identity.
            for(auto &[key, span]: incoming.spans)
            {
                auto [it, inserted] = input.spans.try_emplace(key, span);
                changed |= inserted;
                if(it->second.owner && it->second.owner != span.owner)
                {
                    it->second.owner.reset();
                    changed = true;
                }
            }
            llvm::SmallVector<const VarDecl *> forget;
            for(auto &[var, fact]: input.locals)
            {
                auto it = incoming.locals.find(var);
                if(it == incoming.locals.end())
                {
                    forget.push_back(var);
                    continue;
                }
                auto &other = it->second;
                auto joined = fact.possible | other.possible;
                if(joined != fact.possible)
                {
                    if((fact.possible & old).none())
                        fact.lost_at = other.lost_at;
                    fact.possible = joined;
                    changed = true;
                }
            }
            for(auto *var: forget)
                input.locals.erase(var);
            return changed || !forget.empty();
        }

        Fact evaluate(const State &state, const Expr *expr)
        {
            if(!expr)
                return {};
            expr = copy_source(expr);
            if(auto *cleanup = llvm::dyn_cast<ExprWithCleanups>(expr))
                return evaluate(state, cleanup->getSubExpr());
            auto type = expr->getType();
            if(type->isNullPtrType() ||
               classify(type) == ReferenceKind::Immediate)
                return {immediate};
            if(llvm::isa<CXXThisExpr>(expr))
                return state.locals.lookup(State::receiver);
            if(auto *ref = llvm::dyn_cast<DeclRefExpr>(expr))
                if(auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl()))
                    if(auto it = state.locals.find(var);
                       it != state.locals.end())
                        return it->second;
            if(auto *cond = llvm::dyn_cast<ConditionalOperator>(expr))
                return {evaluate(state, cond->getTrueExpr()).possible |
                        evaluate(state, cond->getFalseExpr()).possible};
            // Dereferencing a pointer-to-pointer reads a different identity.
            if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
               op && op->getOpcode() == UO_Deref &&
               is_heap_object(type->getAsCXXRecordDecl()))
                return evaluate(state, op->getSubExpr());
            if(auto *call = llvm::dyn_cast<CallExpr>(expr))
            {
                auto *fn = call->getDirectCallee();
                if(auto *method = llvm::dyn_cast_or_null<CXXMethodDecl>(fn);
                   method && method->isStatic() && method->getIdentifier() &&
                   method->getName() == "none" &&
                   method->getParent()->getQualifiedNameAsString() ==
                       "cl::Optional")
                    return {immediate};
                if(allocation(fn))
                    return {fresh(payload(type))};
                if(has_stable_factory_result(call))
                {
                    auto *method = llvm::dyn_cast<CXXMethodDecl>(fn);
                    if(method && method->isStatic() &&
                       (method->getParent()->getQualifiedNameAsString() ==
                            "cl::Value" ||
                        method->getParent()->getQualifiedNameAsString() ==
                            "cl::TValue"))
                        return {immediate};
                    return {old | remembered};
                }
                if(auto *source = identity_source(call))
                    return evaluate(state, source);
            }
            if(auto *record = payload(type);
               record && is_heap_object(record) &&
               placement(record) == Placement::Stable)
                return {old | remembered | immediate};
            return {};
        }

        struct Write
        {
            const Expr *target;
            // No single child can justify an aggregate or range write.
            const Expr *value;
            AddressKind kind = AddressKind::Storage;
        };

        std::optional<Write> pointer_write(const CallExpr *call)
        {
            auto *callee = call->getDirectCallee();
            if(!callee || !callee->getIdentifier() || !call->getNumArgs())
                return std::nullopt;
            auto *dest = call->getArg(0);
            if(callee->getName() == "construct_at" &&
               callee->isInStdNamespace() && dest->getType()->isPointerType())
            {
                auto type = dest->getType()->getPointeeType();
                auto kind = classify(type);
                if(kind == ReferenceKind::Snapshot && call->getNumArgs() == 2)
                    return Write{dest, call->getArg(1), AddressKind::Pointee};
                // An entry can install multiple references, even when
                // copied from a single constructor argument.
                if(type->isRecordType() && kind == ReferenceKind::Untracked)
                    return Write{dest, nullptr, AddressKind::Pointee};
                return std::nullopt;
            }

            // Include fortified libc calls. Their fourth argument is the
            // destination bound, not the number of bytes written.
            if(call->getNumArgs() < 3)
                return std::nullopt;
            switch(callee->getMemoryFunctionKind())
            {
                case Builtin::BImemcpy:
                case Builtin::BImemmove:
                case Builtin::BI__builtin_memcpy:
                case Builtin::BI__builtin_memmove:
                case Builtin::BI__builtin___memcpy_chk:
                case Builtin::BI__builtin___memmove_chk:
                    break;
                default:
                    return std::nullopt;
            }
            auto count = call->getArg(2)->getIntegerConstantExpr(
                callee->getASTContext());
            if(count && count->isZero())
                return std::nullopt;
            return Write{dest, nullptr, AddressKind::Pointee};
        }

        // A direct assignment to a local Value's pointer payload replaces
        // the tagged value. Leave writes through aliases and heap slots alone.
        const Expr *assignment_target(const Expr *lhs)
        {
            auto *target = lhs->IgnoreParenImpCasts();
            auto *ptr = llvm::dyn_cast<MemberExpr>(target);
            if(!ptr || ptr->isArrow() ||
               ptr->getMemberDecl()->getName() != "ptr")
                return target;
            auto *as = llvm::dyn_cast<MemberExpr>(
                ptr->getBase()->IgnoreParenImpCasts());
            if(!as || as->isArrow() || as->getMemberDecl()->getName() != "as")
                return target;
            auto *ref = llvm::dyn_cast<DeclRefExpr>(
                as->getBase()->IgnoreParenImpCasts());
            auto *var = ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
            if(!var || !var->hasLocalStorage() ||
               var->getType()->isReferenceType())
                return target;
            auto *record = var->getType()->getAsCXXRecordDecl();
            if(record && record->getQualifiedNameAsString() == "cl::Value")
                return ref;
            return target;
        }

        std::optional<Write> write(const Stmt *stmt)
        {
            if(auto *call = llvm::dyn_cast<CallExpr>(stmt))
                if(auto op = pointer_write(call))
                    return op;
            if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
               op && op->getOperator() == OO_Equal && op->getNumArgs() == 2)
                return Write{op->getArg(0)->IgnoreParenImpCasts(),
                             op->getArg(1)};
            if(auto *call = llvm::dyn_cast<CXXMemberCallExpr>(stmt);
               call && call->getNumArgs() == 1 && call->getMethodDecl() &&
               call->getMethodDecl()->getOverloadedOperator() == OO_Equal)
                return Write{
                    call->getImplicitObjectArgument()->IgnoreParenImpCasts(),
                    call->getArg(0)};
            if(auto *op = llvm::dyn_cast<BinaryOperator>(stmt);
               op && op->getOpcode() == BO_Assign)
                return Write{assignment_target(op->getLHS()), op->getRHS()};
            return std::nullopt;
        }

        class StoreCheck
        {
            const FunctionDecl &fn;
            const FunctionCFG &flow;
            detail::StableUses uses;

            std::optional<StorageOrigin> origin(const State &state,
                                                Address address)
            {
                for(;;)
                {
                    auto *expr = address.expr;
                    if(auto *choice = llvm::dyn_cast<ConditionalOperator>(expr))
                    {
                        auto a = origin(state,
                                        {choice->getTrueExpr(), address.kind});
                        auto b = origin(state,
                                        {choice->getFalseExpr(), address.kind});
                        if(a && b && a->owner != b->owner)
                            return StorageOrigin{};
                        return a ? a : b;
                    }
                    if(address.kind == AddressKind::Storage)
                    {
                        if(auto *member = llvm::dyn_cast<MemberExpr>(expr))
                            if(auto *field = llvm::dyn_cast<FieldDecl>(
                                   member->getMemberDecl());
                               field && traced_array(field))
                                return StorageOrigin{
                                    binding(member->getBase())};
                    }
                    else
                    {
                        if(auto *ref = llvm::dyn_cast<DeclRefExpr>(expr))
                            if(auto *var =
                                   llvm::dyn_cast<VarDecl>(ref->getDecl()))
                                if(auto it = state.spans.find(var);
                                   it != state.spans.end())
                                    return it->second;
                        if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
                           op && op->isIncrementDecrementOp() &&
                           op->getType()->isPointerType())
                        {
                            address =
                                Address(op->getSubExpr(), AddressKind::Pointee);
                            continue;
                        }
                        if(auto *cast = llvm::dyn_cast<ExplicitCastExpr>(expr);
                           cast && cast->getType()->isPointerType() &&
                           cast->getSubExpr()->getType()->isPointerType())
                        {
                            address = Address(cast->getSubExpr(),
                                              AddressKind::Pointee);
                            continue;
                        }
                        if(auto *call = llvm::dyn_cast<CallExpr>(expr))
                        {
                            if(auto *callee = call->getDirectCallee();
                               callee && callee->getIdentifier() &&
                               callee->getName() == "launder" &&
                               callee->isInStdNamespace() &&
                               call->getNumArgs() == 1 &&
                               call->getType()->isPointerType() &&
                               call->getArg(0)->getType()->isPointerType())
                            {
                                address = Address(call->getArg(0),
                                                  AddressKind::Pointee);
                                continue;
                            }
                            return accessor_origin(call);
                        }
                    }
                    auto base = address.base();
                    if(!base)
                        return std::nullopt;
                    address = *base;
                }
            }

            std::optional<StorageOrigin> accessor_origin(const CallExpr *call)
            {
                auto *method = llvm::dyn_cast_or_null<CXXMethodDecl>(
                    call->getDirectCallee());
                if(!method || !method->getIdentifier() ||
                   !method->getReturnType()->isPointerType())
                    return std::nullopt;
                auto name = method->getName();
                auto type = method->getParent()->getQualifiedNameAsString();
                // Property slots belong to the receiver, including when the
                // receiver is itself an OverflowSlots object.
                if(method->getNumParams() == 0 &&
                   ((name == "inline_slot_base" &&
                     (type == "cl::Object" ||
                      type == "cl::InlineSlotObject")) ||
                    (name == "slot_value_base" && type == "cl::OverflowSlots")))
                {
                    auto *member = llvm::dyn_cast<CXXMemberCallExpr>(call);
                    auto *element = payload(method->getReturnType());
                    if(member && element &&
                       element->getQualifiedNameAsString() == "cl::Value")
                        return StorageOrigin{
                            binding(member->getImplicitObjectArgument())};
                }
                if(type == "cl::ValueArray" && method->isStatic() &&
                   name == "storage_data" && call->getNumArgs() == 1)
                {
                    auto *record = payload(method->getParamDecl(0)->getType());
                    if(record && record->getQualifiedNameAsString() ==
                                     "cl::ValueArrayBacking")
                        return StorageOrigin{binding(call->getArg(0))};
                }
                return std::nullopt;
            }

            void bind(State &state, const VarDecl *var, const Expr *value)
            {
                if(!var || !var->hasLocalStorage() ||
                   var->getType()->isReferenceType())
                    return;
                // Rebinding an owner cannot redirect existing interior
                // pointers.
                for(auto &[key, span]: state.spans)
                    if(span.owner == var)
                        span.owner.reset();
                if(var->getType()->isPointerType())
                {
                    auto span =
                        value ? origin(state, {value, AddressKind::Pointee})
                              : std::nullopt;
                    if(span)
                    {
                        if(!uses.allows(var))
                            span->owner.reset();
                        state.spans[var] = *span;
                    }
                    else
                        state.spans.erase(var);
                }
                // Pair proofs also cover tagged types without generation facts.
                state.safe_pairs.remove_if([&](Pair pair) {
                    return pair.first == var || pair.second == var;
                });
                if(classify(var->getType()) != ReferenceKind::Snapshot)
                    return;
                auto fact = evaluate(state, value);
                if(fact.possible == unknown || !uses.allows(var))
                    state.locals.erase(var);
                else
                    state.locals[var] = fact;
            }

            // A present null binding denotes this. An absent binding has
            // no reusable identity (for example a field load).
            std::optional<Binding> binding(const Expr *expr)
            {
                auto *base = copy_source(expr);
                if(llvm::isa<CXXThisExpr>(base))
                    return State::receiver;
                auto *ref = llvm::dyn_cast<DeclRefExpr>(base);
                auto *var =
                    ref ? llvm::dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
                if(!var || var->getDeclContext() != &fn ||
                   !var->hasLocalStorage() ||
                   var->getType()->isReferenceType() || !uses.allows(var))
                    return std::nullopt;
                return var;
            }

            void apply_barrier(State &state, const CallExpr *call)
            {
                auto contract = barrier_contract(call);
                if(!contract)
                    return;
                auto effect = contract->effect;
                auto *base = call->getArg(contract->owner);
                auto owner = binding(base);
                if(!owner)
                    return;
                if(effect == BarrierEffect::Pair)
                {
                    auto *value = call->getArg(*contract->child);
                    // Keep the pair even when a stronger fact on this path
                    // would be lost at a later join.
                    if(auto key = binding(value))
                        state.safe_pairs.insert({*owner, *key});
                    auto child = evaluate(state, value);
                    if((child.possible & young).none())
                        return;
                    if(child.possible == young)
                        effect = BarrierEffect::Owner;
                }
                state.remember(*owner, evaluate(state, base), effect);
            }

            void diagnose_field(const State &state, const MemberExpr *target,
                                const Expr *value)
            {
                auto *field =
                    llvm::dyn_cast<FieldDecl>(target->getMemberDecl());
                if(!field)
                    return;
                auto *parent =
                    llvm::dyn_cast<CXXRecordDecl>(field->getParent());
                if(!parent)
                    return;
                const Expr *base = target->getBase()->IgnoreParenImpCasts();
                if(!is_heap_object(parent))
                {
                    if(!vm_array(parent) || field->getName() != "backing")
                        return;
                    // A nested array belongs to the enclosing heap object.
                    // Inside reserve, this names only the embedded array.
                    Address address(base, target->isArrow()
                                              ? AddressKind::Pointee
                                              : AddressKind::Storage);
                    while(auto next = address.base())
                        address = *next;
                    base = address.expr;
                }
                if(auto *ref = llvm::dyn_cast<DeclRefExpr>(base))
                    if(auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl());
                       var && var->hasLocalStorage() &&
                       var->getType()->isRecordType())
                        return;
                bool known = is_heap_object(payload(base->getType()));
                check_store(state, known ? binding(base) : std::nullopt,
                            known ? evaluate(state, base) : Fact{}, value,
                            target->getMemberLoc(),
                            field->getQualifiedNameAsString());
            }

            void diagnose(const State &state, Write op)
            {
                if(op.kind == AddressKind::Storage &&
                   op.target->getType()->isArithmeticType())
                    return;
                auto span = origin(state, {op.target, op.kind});
                // A Member inside a traced array belongs to the backing object.
                if(!span)
                {
                    if(op.kind == AddressKind::Storage &&
                       slot(op.target->getType()))
                        if(auto *field = llvm::dyn_cast<MemberExpr>(op.target))
                            diagnose_field(state, field, op.value);
                    return;
                }
                auto owner =
                    span->owner ? state.locals.lookup(*span->owner) : Fact{};
                check_store(state, span->owner, owner, op.value,
                            op.target->getExprLoc(), "traced array element");
            }

            void check_store(const State &state, std::optional<Binding> dest,
                             Fact owner, const Expr *value,
                             clang::SourceLocation location,
                             llvm::StringRef label)
            {
                if(dest && *dest == State::receiver &&
                   llvm::isa<CXXConstructorDecl>(fn))
                    return;
                if((owner.possible & old).none() ||
                   (value && (evaluate(state, value).possible & young).none()))
                    return;
                if(value && !state.safe_pairs.empty())
                {
                    auto source = binding(value);
                    if(dest && source &&
                       state.safe_pairs.contains({*dest, *source}))
                        return;
                }
                auto &ctx = fn.getASTContext();
                auto &diag = ctx.getDiagnostics();
                if(!value)
                {
                    auto warning = diag.getCustomDiagID(
                        DiagnosticsEngine::Warning,
                        "missing write barrier for '%0': owner may be "
                        "unremembered old and the store may include young "
                        "references in %1");
                    std::string context;
                    llvm::raw_string_ostream out(context);
                    fn.getNameForDiagnostic(out, ctx.getPrintingPolicy(), true);
                    diag.Report(location, warning) << label << context;
                }
                else
                {
                    auto warning =
                        diag.getCustomDiagID(DiagnosticsEngine::Warning,
                                             "missing write barrier for '%0': "
                                             "owner may be unremembered "
                                             "old and '%1' may be young");
                    std::string child;
                    llvm::raw_string_ostream out(child);
                    value->printPretty(out, nullptr, ctx.getPrintingPolicy());
                    diag.Report(location, warning) << label << child;
                }
                if(owner.lost_at)
                {
                    auto note = diag.getCustomDiagID(
                        DiagnosticsEngine::Note,
                        "possible safepoint here can promote the owner or "
                        "clear its remembered state");
                    diag.Report(owner.lost_at->getExprLoc(), note);
                }
            }

            // Only the false edge of a direct predicate proves this pair.
            // A shared successor may also be reached without the check.
            void apply_barrier_guard(const CFGBlock &block, State &state)
            {
                if(block.pred_size() != 1)
                    return;
                const CFGBlock *pred = *block.pred_begin();
                if(!pred || pred->succ_size() != 2 ||
                   (pred->succ_begin() + 1)->getReachableBlock() != &block)
                    return;
                auto *branch =
                    llvm::dyn_cast_or_null<IfStmt>(pred->getTerminatorStmt());
                if(!branch)
                    return;
                auto *call = llvm::dyn_cast<CallExpr>(
                    branch->getCond()->IgnoreParenImpCasts());
                auto *callee = call ? call->getDirectCallee() : nullptr;
                if(!callee || !callee->getIdentifier() ||
                   callee->getName() != "needs_write_barrier" ||
                   callee->getQualifiedNameAsString() !=
                       "cl::needs_write_barrier" ||
                   callee->getTemplatedKind() != FunctionDecl::TK_NonTemplate ||
                   callee->getNumParams() != 2 || callee->isVariadic() ||
                   !callee->getReturnType()->isBooleanType() ||
                   flow.barrier_safepoints.contains(call))
                    return;
                auto owner_type = callee->getParamDecl(0)->getType();
                auto child_type = callee->getParamDecl(1)->getType();
                if(!owner_type->isPointerType() ||
                   owner_type->getPointeeType().hasQualifiers())
                    return;
                auto *object =
                    owner_type->getPointeeType()->getAsCXXRecordDecl();
                auto *value = child_type->getAsCXXRecordDecl();
                if(!object ||
                   object->getQualifiedNameAsString() != "cl::HeapObject" ||
                   !value || value->getQualifiedNameAsString() != "cl::Value")
                    return;
                auto owner = binding(call->getArg(0));
                auto child = binding(call->getArg(1));
                if(owner && child)
                    state.safe_pairs.insert({*owner, *child});
            }

            void transfer(const CFGBlock &block, State &state, bool report)
            {
                apply_barrier_guard(block, state);
                for(const auto &element: block)
                {
                    auto *stmt = flow.statement(element);
                    if(!stmt)
                        continue;
                    if(auto *expr = llvm::dyn_cast<Expr>(stmt);
                       expr && flow.barrier_safepoints.contains(expr))
                        state.safepoint(expr);
                    if(auto *call = llvm::dyn_cast<CallExpr>(stmt))
                        apply_barrier(state, call);
                    if(auto *decl = llvm::dyn_cast<DeclStmt>(stmt))
                    {
                        for(auto *d: decl->decls())
                            if(auto *var = llvm::dyn_cast<VarDecl>(d))
                                bind(state, var, var->getInit());
                    }
                    else if(auto op = write(stmt))
                    {
                        if(auto *ref = llvm::dyn_cast<DeclRefExpr>(op->target);
                           ref && op->kind == AddressKind::Storage)
                            bind(state, llvm::dyn_cast<VarDecl>(ref->getDecl()),
                                 op->value);
                        else if(report)
                            diagnose(state, *op);
                    }
                }
            }

        public:
            StoreCheck(const FunctionDecl &fn, const FunctionCFG &flow)
                : fn(fn), flow(flow), uses(fn)
            {
            }
            void run()
            {
                bool has_store = false;
                for(auto *block: flow.reachable)
                    for(const auto &element: *block)
                        if(auto *stmt = flow.statement(element))
                            if(auto op = write(stmt))
                            {
                                if(op->kind == AddressKind::Storage)
                                    uses.record_assignment(stmt, op->target);
                                if(op->kind == AddressKind::Pointee ||
                                   !llvm::isa<DeclRefExpr>(op->target))
                                    has_store = true;
                            }
                if(!has_store)
                    return;
                std::vector<State> inputs(flow.cfg->getNumBlockIDs());
                propagate(flow, inputs,
                          [&](const CFGBlock &block, State &state) {
                              transfer(block, state, false);
                          });
                for(auto *block: flow.reachable)
                {
                    auto state = inputs[block->getBlockID()];
                    transfer(*block, state, true);
                }
            }
        };
    }  // namespace

    void StoreCandidates::observe(const clang::Stmt *stmt)
    {
        using namespace clang;
        auto *expr = llvm::dyn_cast<Expr>(stmt);
        if(!expr || expr->isTypeDependent() || expr->getType().isNull())
            return;
        auto type = expr->getType();
        if(!traced_slot)
        {
            traced_slot = slot(type);
            if(auto *ctor = llvm::dyn_cast<CXXConstructExpr>(expr))
                traced_slot |=
                    ctor->getConstructor()->isCopyOrMoveConstructor();
            if(auto *call = llvm::dyn_cast<CallExpr>(expr))
            {
                auto *callee = call->getDirectCallee();
                if(!callee || callee->getOverloadedOperator() == OO_Equal)
                    traced_slot = true;
                else if(callee->getIdentifier())
                {
                    auto name = callee->getName();
                    traced_slot |= name == "construct_at" ||
                                   name.contains("memcpy") ||
                                   name.contains("memmove");
                }
            }
        }
        if(!heap_pointer && type->isPointerType())
            heap_pointer = is_heap_object(payload(type));
        if(!managed_value && type->isRecordType())
            managed_value = classify(type) != ReferenceKind::Untracked;
    }

    void check_write_barriers(const clang::FunctionDecl &fn,
                              const FunctionCFG &flow)
    {
        StoreCheck(fn, flow).run();
    }
}  // namespace cloverlint
