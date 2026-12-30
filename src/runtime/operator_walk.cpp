#include "runtime/operator_walk.h"
#include "object_model/identity.h"

#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/object.h"
#include "runtime/method_call.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cassert>

namespace cl
{
    static Value trusted_truth_default_true(ThreadState *thread, Value receiver)
    {
        (void)thread;
        (void)receiver;
        return Value::True();
    }

    using TruthDefaultTrueHandler =
        TrustedHandlerDefinition<trusted_truth_default_true,
                                 TrustedHandlerEffects::None>;

    void register_truthiness_dispatch_handlers(VirtualMachine &vm)
    {
        TruthDefaultTrueHandler::register_with(vm);
    }

    OperatorWalkDescriptor OperatorWalkDescriptor::native_result(Value result)
    {
        OperatorWalkDescriptor descriptor;
        descriptor.status = OperatorWalkStatus::NativeResult;
        descriptor.result = result;
        return descriptor;
    }

    OperatorWalkDescriptor OperatorWalkDescriptor::propagate_pending_exception()
    {
        OperatorWalkDescriptor descriptor;
        descriptor.status = OperatorWalkStatus::PropagatePendingException;
        return descriptor;
    }

    OperatorWalkDescriptor OperatorWalkDescriptor::call_untrusted_function(
        OperatorStepAction action, uint32_t resume_index,
        OperatorOperandOrder operand_order, ShapeKey operand0_shape_key,
        ShapeKey operand1_shape_key, TValue<Function> function, uint32_t n_args,
        FunctionCallAdaptation adaptation, bool has_self,
        ValidityCell *operand0_lookup_validity_cell,
        ValidityCell *operand1_lookup_validity_cell)
    {
        OperatorWalkDescriptor descriptor;
        descriptor.status = OperatorWalkStatus::CallUntrustedFunction;
        descriptor.action = action;
        descriptor.resume_index = resume_index;
        descriptor.operand_order = operand_order;
        descriptor.cache_entry = OperatorInlineCache::untrusted_function_call(
            operand0_shape_key, operand1_shape_key, function.extract(),
            function.extract()->code_object.extract(), n_args, resume_index,
            operand_order == OperatorOperandOrder::Reflected, has_self,
            adaptation, operand0_lookup_validity_cell,
            operand1_lookup_validity_cell);
        return descriptor;
    }

    OperatorWalkDescriptor OperatorWalkDescriptor::call_trusted_handler(
        OperatorStepAction action, ShapeKey operand0_shape_key,
        ShapeKey operand1_shape_key, TrustedResolution resolution,
        ValidityCell *operand0_lookup_validity_cell,
        ValidityCell *operand1_lookup_validity_cell)
    {
        OperatorWalkDescriptor descriptor;
        descriptor.status = OperatorWalkStatus::CallTrustedHandler;
        descriptor.action = action;
        descriptor.cache_entry = OperatorInlineCache::trusted_handler_call(
            operand0_shape_key, operand1_shape_key, resolution,
            operand0_lookup_validity_cell, operand1_lookup_validity_cell);
        return descriptor;
    }

    static bool operator_step_is_reflected(OperatorStepAction action)
    {
        return operator_step_action_is_reflected(action);
    }

    static TrustedHandlerOperandOrder
    trusted_handler_operand_order_for(OperatorOperandOrder order)
    {
        return order == OperatorOperandOrder::Reflected
                   ? TrustedHandlerOperandOrder::Reflected
                   : TrustedHandlerOperandOrder::Normal;
    }

    static ClassObject *class_of_operand(ThreadState *thread, Value operand)
    {
        return thread->class_of_value(operand);
    }

    static ValidityCell *
    operator_lookup_validity_cell_for_operand(ThreadState *thread,
                                              Value operand)
    {
        return class_of_operand(thread, operand)
            ->get_or_create_mro_shape_and_contents_validity_cell(thread);
    }

    [[noreturn]] static void debug_operator_table_exhausted()
    {
        assert(false && "operator dispatch table exhausted");
        __builtin_unreachable();
    }

    static OperatorWalkDescriptor
    operator_walk_raise_type_error(ThreadState *thread, const wchar_t *message)
    {
        (void)thread->set_pending_builtin_exception_string(L"TypeError",
                                                           message);
        return OperatorWalkDescriptor::propagate_pending_exception();
    }

    static OperatorWalkDescriptor operator_walk_raise_unsupported(
        ThreadState *thread, OperatorDispatchTableId table_id, Value operand0)
    {
        switch(table_id)
        {
            case OperatorDispatchTableId::InPlaceAdd:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for +=");

            case OperatorDispatchTableId::InPlaceSub:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for -=");

            case OperatorDispatchTableId::InPlaceMul:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for *=");

            case OperatorDispatchTableId::InPlaceMatMul:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for @=");

            case OperatorDispatchTableId::InPlaceTrueDiv:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for /=");

            case OperatorDispatchTableId::InPlaceFloorDiv:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for //=");

            case OperatorDispatchTableId::InPlaceBinaryPow:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for **=");

            case OperatorDispatchTableId::InPlaceLShift:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for <<=");

            case OperatorDispatchTableId::InPlaceRShift:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for >>=");

            case OperatorDispatchTableId::InPlaceMod:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for %=");

            case OperatorDispatchTableId::InPlaceOr:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for |=");

            case OperatorDispatchTableId::InPlaceAnd:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for &=");

            case OperatorDispatchTableId::InPlaceXor:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for ^=");

            case OperatorDispatchTableId::Add:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for +");

            case OperatorDispatchTableId::Sub:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for -");

            case OperatorDispatchTableId::Mul:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for *");

            case OperatorDispatchTableId::MatMul:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for @");

            case OperatorDispatchTableId::BinaryPow:
            case OperatorDispatchTableId::TernaryPow:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for **");

            case OperatorDispatchTableId::TrueDiv:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for /");

            case OperatorDispatchTableId::FloorDiv:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for //");

            case OperatorDispatchTableId::Mod:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for %");

            case OperatorDispatchTableId::LShift:
            case OperatorDispatchTableId::RShift:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for shift");

            case OperatorDispatchTableId::And:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for &");

            case OperatorDispatchTableId::Xor:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for ^");

            case OperatorDispatchTableId::Or:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type(s) for |");

            case OperatorDispatchTableId::Neg:
            case OperatorDispatchTableId::Pos:
            case OperatorDispatchTableId::Invert:
                return operator_walk_raise_type_error(
                    thread, L"unsupported operand type for unary arithmetic");

            case OperatorDispatchTableId::Contains:
                return operator_walk_raise_type_error(
                    thread, L"argument is not a container or iterable");

            case OperatorDispatchTableId::GetItem:
                return operator_walk_raise_type_error(
                    thread, L"object is not subscriptable");

            case OperatorDispatchTableId::SetItem:
                return operator_walk_raise_type_error(
                    thread,
                    operand0.is_ptr() &&
                            operand0.get_ptr()->native_layout_id() ==
                                NativeLayoutId::Tuple
                        ? L"'tuple' object does not support item assignment"
                        : L"object is not subscriptable");

            case OperatorDispatchTableId::DelItem:
                return operator_walk_raise_type_error(
                    thread,
                    operand0.is_ptr() &&
                            operand0.get_ptr()->native_layout_id() ==
                                NativeLayoutId::Tuple
                        ? L"'tuple' object does not support item deletion"
                        : L"object is not subscriptable");

            case OperatorDispatchTableId::CompareEq:
            case OperatorDispatchTableId::CompareNe:
            case OperatorDispatchTableId::CompareLt:
            case OperatorDispatchTableId::CompareLe:
            case OperatorDispatchTableId::CompareGt:
            case OperatorDispatchTableId::CompareGe:
            case OperatorDispatchTableId::Truthiness:
            case OperatorDispatchTableId::Count:
                break;
        }

        assert(false && "unsupported operator fallback for table");
        __builtin_unreachable();
    }

    static bool resolve_applicable_operator_method(
        ThreadState *thread, const OperatorStep &step, Value receiver,
        Value operand0, Value operand1, TValue<String> method_name,
        AttributeReadDescriptor &method_descriptor)
    {
        method_descriptor = AttributeReadDescriptor::not_found();
        switch(step.applicability)
        {
            case OperatorStepApplicability::Always:
            case OperatorStepApplicability::IfMethodFound:
                method_descriptor = resolve_special_method_read_descriptor(
                    thread, receiver, method_name);
                return method_descriptor.is_found();

            case OperatorStepApplicability::
                IfMethodFoundAndOperands01TypesDiffer:
                if(class_of_operand(thread, operand0) ==
                   class_of_operand(thread, operand1))
                {
                    return false;
                }
                method_descriptor = resolve_special_method_read_descriptor(
                    thread, receiver, method_name);
                return method_descriptor.is_found();

            case OperatorStepApplicability::IfArithmeticReflectedPriority:
                assert(operator_step_is_reflected(step.action));
                method_descriptor =
                    resolve_reflected_priority_special_method_read_descriptor(
                        thread, receiver, operand0, method_name);
                return method_descriptor.is_found();

            case OperatorStepApplicability::IfRichComparisonReflectedPriority:
                {
                    ClassObject *left_class =
                        class_of_operand(thread, operand0);
                    ClassObject *right_class =
                        class_of_operand(thread, operand1);
                    if(left_class == right_class ||
                       !is_subclass_of(right_class, left_class))
                    {
                        return false;
                    }
                    method_descriptor = resolve_special_method_read_descriptor(
                        thread, receiver, method_name);
                    return method_descriptor.is_found();
                }
        }

        __builtin_unreachable();
    }

    enum class GenericStepFlow
    {
        Return,
        Advance,
        Raise,
    };

    struct GenericStepResult
    {
        GenericStepFlow flow;
        Value value;
    };

    [[nodiscard]] NOINLINE static GenericStepResult run_generic_operator_step(
        ThreadState &thread, OperatorWalkCallbacks &callbacks,
        const AttributeReadDescriptor &selected, OperatorOperandOrder order,
        uint32_t n_user_args, OperatorBindingErrorPolicy binding_errors,
        Value &operand0, Value &operand1, Value &operand2)
    {
        StackRoot<> arg0(&thread, operand0);
        StackRoot<> arg1(&thread, operand1);
        StackRoot<> arg2(&thread, operand2);
        OperatorCallbackFrame frame{callbacks.fp, callbacks.pc, callbacks.code,
                                    callbacks.accumulator};
        OperatorCallResult call = invoke_operator_candidate_slow(
            thread, frame, selected, arg0, arg1, arg2, order, n_user_args);
        operand0 = arg0.value();
        operand1 = arg1.value();
        operand2 = arg2.value();

        if(call.outcome == OperatorCallOutcome::BindingFailed &&
           binding_errors ==
               OperatorBindingErrorPolicy::AttributeErrorAsMissing &&
           thread.pending_exception_kind() == PendingExceptionKind::Object &&
           is_subclass_of(thread.pending_exception_object()
                              .raw_value()
                              .get_ptr()
                              ->get_shape()
                              ->get_class(),
                          thread.class_for_builtin_name(L"AttributeError")))
        {
            thread.clear_pending_exception();
            return {GenericStepFlow::Advance, Value::not_present()};
        }
        if(call.outcome != OperatorCallOutcome::Returned)
        {
            return {GenericStepFlow::Raise, Value::exception_marker()};
        }
        if(callbacks.policy == NotImplementedPolicy::ContinueWalk &&
           call.value.is_not_implemented_singleton())
        {
            return {GenericStepFlow::Advance, Value::not_present()};
        }
        return {GenericStepFlow::Return, call.value};
    }

    OperatorWalkDescriptor walk_operator_table_impl(
        ThreadState *thread, OperatorDispatchTableId table_id,
        uint32_t start_index, OperatorCacheability cacheability, Value operand0,
        Value operand1, Value operand2, OperatorWalkCallbacks *callbacks)
    {
        VirtualMachine *vm = thread->get_machine();
        const OperatorDispatchTable &table =
            vm->operator_dispatch_table(table_id);
        ShapeKey operand0_shape_key = ShapeKey::from_value(operand0);
        ShapeKey operand1_shape_key = ShapeKey::from_value(operand1);

        uint32_t index = start_index;
        while(index < table.n_steps)
        {
            const OperatorStep &step = table.step(uint8_t(index));
            uint32_t failed_applicability_index = index + 1 + step.else_skip;

            switch(step.action)
            {
                case OperatorStepAction::TruthDefaultTrue:
                    {
                        assert(table_id == OperatorDispatchTableId::Truthiness);
                        assert(step.applicability ==
                               OperatorStepApplicability::Always);
                        if(cacheability == OperatorCacheability::Uncacheable)
                        {
                            return OperatorWalkDescriptor::native_result(
                                Value::True());
                        }
                        // This MRO cell guards both preceding negative lookups.
                        return OperatorWalkDescriptor::call_trusted_handler(
                            step.action, operand0_shape_key, operand1_shape_key,
                            TruthDefaultTrueHandler::resolution(),
                            operator_lookup_validity_cell_for_operand(thread,
                                                                      operand0),
                            nullptr);
                    }

                case OperatorStepAction::IdentityEq:
                    assert(step.applicability ==
                           OperatorStepApplicability::Always);
                    return OperatorWalkDescriptor::native_result(
                        python_is(operand0, operand1) ? Value::True()
                                                      : Value::False());

                case OperatorStepAction::IdentityNe:
                    assert(step.applicability ==
                           OperatorStepApplicability::Always);
                    return OperatorWalkDescriptor::native_result(
                        !python_is(operand0, operand1) ? Value::True()
                                                       : Value::False());

                case OperatorStepAction::RaiseOrdering:
                    assert(step.applicability ==
                           OperatorStepApplicability::Always);
                    return operator_walk_raise_type_error(
                        thread, L"unsupported operand type(s) for comparison");

                case OperatorStepAction::RaiseUnsupported:
                    assert(step.applicability ==
                           OperatorStepApplicability::Always);
                    return operator_walk_raise_unsupported(thread, table_id,
                                                           operand0);

                case OperatorStepAction::CallIterMembershipFallback:
                case OperatorStepAction::CallSequenceMembershipFallback:
                    {
                        assert(step.applicability ==
                               OperatorStepApplicability::IfMethodFound);
                        assert(step.dunder_name != nullptr);
                        Value receiver = operand0;
                        AttributeReadDescriptor method_descriptor =
                            AttributeReadDescriptor::not_found();
                        TValue<String> method_name =
                            TValue<String>::from_oop(step.dunder_name);
                        if(!resolve_applicable_operator_method(
                               thread, step, receiver, operand0, operand1,
                               method_name, method_descriptor))
                        {
                            index = failed_applicability_index;
                            continue;
                        }

                        if(step.action ==
                               OperatorStepAction::CallIterMembershipFallback &&
                           callbacks != nullptr &&
                           method_descriptor.plan.kind !=
                               AttributeReadPlanKind::BindFunctionReceiver)
                        {
                            GenericStepResult iter = run_generic_operator_step(
                                *thread, *callbacks, method_descriptor,
                                OperatorOperandOrder::Normal, 0,
                                step.binding_errors, operand0, operand1,
                                operand2);
                            if(iter.flow == GenericStepFlow::Advance)
                            {
                                cacheability =
                                    OperatorCacheability::Uncacheable;
                                operand0_shape_key =
                                    ShapeKey::from_value(operand0);
                                operand1_shape_key =
                                    ShapeKey::from_value(operand1);
                                index = failed_applicability_index;
                                continue;
                            }
                            if(iter.flow == GenericStepFlow::Raise)
                            {
                                return OperatorWalkDescriptor::
                                    propagate_pending_exception();
                            }

                            OperatorCallbackFrame frame{
                                callbacks->fp, callbacks->pc, callbacks->code,
                                callbacks->accumulator};
                            Value found = search_acquired_iterator_with_reentry(
                                *thread, frame, iter.value, operand1);
                            if(found.is_exception_marker())
                            {
                                return OperatorWalkDescriptor::
                                    propagate_pending_exception();
                            }
                            return OperatorWalkDescriptor::native_result(found);
                        }

                        TValue<Function> function =
                            step.action == OperatorStepAction::
                                               CallIterMembershipFallback
                                ? vm->membership_iter_fallback_function()
                                : vm->membership_sequence_fallback_function();
                        uint32_t n_args = 2;
                        if(!function.extract()
                                ->accepts_positional_only_call_arity(n_args))
                        {
                            return operator_walk_raise_type_error(
                                thread, L"wrong number of arguments");
                        }

                        FunctionCallAdaptation adaptation =
                            function_call_adaptation_for_positional_call(
                                function, n_args);
                        ValidityCell *operand0_lookup_validity_cell = nullptr;
                        if(cacheability != OperatorCacheability::Uncacheable)
                        {
                            operand0_lookup_validity_cell =
                                operator_lookup_validity_cell_for_operand(
                                    thread, operand0);
                        }

                        return OperatorWalkDescriptor::call_untrusted_function(
                            step.action, index + 1,
                            OperatorOperandOrder::Normal, operand0_shape_key,
                            ShapeKey::from_value(Value::not_present()),
                            function, n_args, adaptation, false,
                            operand0_lookup_validity_cell, nullptr);
                    }

                case OperatorStepAction::CallUnary:
                    {
                        assert(step.dunder_name != nullptr);

                        Value receiver = operand0;
                        AttributeReadDescriptor method_descriptor =
                            AttributeReadDescriptor::not_found();
                        TValue<String> method_name =
                            TValue<String>::from_oop(step.dunder_name);
                        if(!resolve_applicable_operator_method(
                               thread, step, receiver, operand0, operand1,
                               method_name, method_descriptor))
                        {
                            index = failed_applicability_index;
                            continue;
                        }

                        Value callable;
                        Value self;
                        MethodCallTargetStatus target_status =
                            prepare_method_call_target_from_descriptor(
                                receiver, method_descriptor, callable, self);
                        assert(target_status !=
                               MethodCallTargetStatus::Missing);
                        const bool needs_descriptor =
                            target_status ==
                            MethodCallTargetStatus::RequiresDescriptorDispatch;
                        if(needs_descriptor ||
                           !has_native_layout<Function>(callable))
                        {
                            if(callbacks == nullptr)
                            {
                                return operator_walk_raise_type_error(
                                    thread,
                                    needs_descriptor
                                        ? L"descriptor __get__ requires "
                                          L"interpreter dispatch"
                                        : L"object is not callable");
                            }
                            GenericStepResult result =
                                run_generic_operator_step(
                                    *thread, *callbacks, method_descriptor,
                                    OperatorOperandOrder::Normal, 0,
                                    step.binding_errors, operand0, operand1,
                                    operand2);
                            switch(result.flow)
                            {
                                case GenericStepFlow::Return:
                                    {
                                        auto descriptor =
                                            OperatorWalkDescriptor::
                                                native_result(result.value);
                                        descriptor.cache_entry
                                            .truth_result_kind =
                                            step.truth_result_kind;
                                        return descriptor;
                                    }
                                case GenericStepFlow::Raise:
                                    return OperatorWalkDescriptor::
                                        propagate_pending_exception();
                                case GenericStepFlow::Advance:
                                    // A callback may change later lookups. A
                                    // successful continuation cannot be cached.
                                    cacheability =
                                        OperatorCacheability::Uncacheable;
                                    operand0_shape_key =
                                        ShapeKey::from_value(operand0);
                                    operand1_shape_key =
                                        ShapeKey::from_value(operand1);
                                    ++index;
                                    continue;
                            }
                            __builtin_unreachable();
                        }

                        TValue<Function> function =
                            TValue<Function>::from_value_assumed(callable);
                        bool has_self = !self.is_not_present();
                        uint32_t n_args = has_self ? 1 : 0;
                        if(!function.extract()
                                ->accepts_positional_only_call_arity(n_args))
                        {
                            return operator_walk_raise_type_error(
                                thread, L"wrong number of arguments");
                        }

                        FunctionCallAdaptation adaptation =
                            function_call_adaptation_for_positional_call(
                                function, n_args);
                        TrustedResolution trusted_resolution =
                            TrustedResolution::
                                no_trusted_handler_call_untrusted();
                        CodeObject *target_code_object =
                            function.extract()->code_object.extract();
                        if(target_code_object->trusted_handler_resolver !=
                           nullptr)
                        {
                            TrustedResolution resolution =
                                target_code_object->trusted_handler_resolver(
                                    vm, operand0_shape_key, operand1_shape_key,
                                    TrustedHandlerOperandOrder::Normal,
                                    TrustedHandlerArity::Unary);
                            switch(resolution.kind)
                            {
                                case TrustedResolutionKind::
                                    NoTrustedHandlerCallUntrusted:
                                    break;

                                case TrustedResolutionKind::TrustedHandler:
                                    assert(resolution.arity ==
                                           TrustedHandlerArity::Unary);
                                    trusted_resolution = resolution;
                                    break;

                                case TrustedResolutionKind::
                                    KnownNotImplementedSkipMethod:
                                    if(table_id ==
                                       OperatorDispatchTableId::Truthiness)
                                    {
                                        // Truth fallback requires absence, not
                                        // a resolver's arithmetic skip hint.
                                        break;
                                    }
                                    index = failed_applicability_index;
                                    continue;
                            }
                        }

                        ValidityCell *operand0_lookup_validity_cell = nullptr;
                        if(cacheability != OperatorCacheability::Uncacheable)
                        {
                            operand0_lookup_validity_cell =
                                operator_lookup_validity_cell_for_operand(
                                    thread, operand0);
                        }

                        if(trusted_resolution.has_trusted_handler())
                        {
                            OperatorWalkDescriptor descriptor =
                                OperatorWalkDescriptor::call_trusted_handler(
                                    step.action, operand0_shape_key,
                                    operand1_shape_key, trusted_resolution,
                                    operand0_lookup_validity_cell, nullptr);
                            descriptor.cache_entry.truth_result_kind =
                                step.truth_result_kind;
                            return descriptor;
                        }

                        OperatorWalkDescriptor descriptor =
                            OperatorWalkDescriptor::call_untrusted_function(
                                step.action, index + 1,
                                OperatorOperandOrder::Normal,
                                operand0_shape_key, operand1_shape_key,
                                function, n_args, adaptation, has_self,
                                operand0_lookup_validity_cell, nullptr);
                        descriptor.cache_entry.truth_result_kind =
                            step.truth_result_kind;
                        return descriptor;
                    }

                case OperatorStepAction::CallBinary:
                case OperatorStepAction::CallBinaryReflected:
                case OperatorStepAction::CallTernary:
                case OperatorStepAction::CallTernaryReflected:
                    {
                        assert(step.dunder_name != nullptr);

                        bool reflected =
                            operator_step_is_reflected(step.action);
                        OperatorOperandOrder operand_order =
                            reflected ? OperatorOperandOrder::Reflected
                                      : OperatorOperandOrder::Normal;
                        Value receiver = reflected ? operand1 : operand0;
                        const bool ternary =
                            step.action == OperatorStepAction::CallTernary ||
                            step.action ==
                                OperatorStepAction::CallTernaryReflected;
                        const uint32_t n_user_args = ternary ? 2 : 1;
                        TrustedHandlerArity requested_arity =
                            ternary ? TrustedHandlerArity::Ternary
                                    : TrustedHandlerArity::Binary;

                        AttributeReadDescriptor method_descriptor =
                            AttributeReadDescriptor::not_found();
                        TValue<String> method_name =
                            TValue<String>::from_oop(step.dunder_name);
                        if(!resolve_applicable_operator_method(
                               thread, step, receiver, operand0, operand1,
                               method_name, method_descriptor))
                        {
                            index = failed_applicability_index;
                            continue;
                        }

                        Value callable;
                        Value self;
                        MethodCallTargetStatus target_status =
                            prepare_method_call_target_from_descriptor(
                                receiver, method_descriptor, callable, self);
                        assert(target_status !=
                               MethodCallTargetStatus::Missing);
                        const bool needs_descriptor =
                            target_status ==
                            MethodCallTargetStatus::RequiresDescriptorDispatch;
                        if(needs_descriptor ||
                           !has_native_layout<Function>(callable))
                        {
                            if(callbacks == nullptr)
                            {
                                return operator_walk_raise_type_error(
                                    thread,
                                    needs_descriptor
                                        ? L"descriptor __get__ requires "
                                          L"interpreter dispatch"
                                        : L"object is not callable");
                            }
                            GenericStepResult result =
                                run_generic_operator_step(
                                    *thread, *callbacks, method_descriptor,
                                    operand_order, n_user_args,
                                    step.binding_errors, operand0, operand1,
                                    operand2);
                            switch(result.flow)
                            {
                                case GenericStepFlow::Return:
                                    return OperatorWalkDescriptor::
                                        native_result(result.value);
                                case GenericStepFlow::Raise:
                                    return OperatorWalkDescriptor::
                                        propagate_pending_exception();
                                case GenericStepFlow::Advance:
                                    // A callback may change later lookups. A
                                    // successful continuation cannot be cached.
                                    cacheability =
                                        OperatorCacheability::Uncacheable;
                                    operand0_shape_key =
                                        ShapeKey::from_value(operand0);
                                    operand1_shape_key =
                                        ShapeKey::from_value(operand1);
                                    ++index;
                                    continue;
                            }
                            __builtin_unreachable();
                        }

                        TValue<Function> function =
                            TValue<Function>::from_value_assumed(callable);
                        bool has_self = !self.is_not_present();
                        uint32_t n_args = n_user_args + (has_self ? 1 : 0);
                        if(!function.extract()
                                ->accepts_positional_only_call_arity(n_args))
                        {
                            return operator_walk_raise_type_error(
                                thread, L"wrong number of arguments");
                        }

                        FunctionCallAdaptation adaptation =
                            function_call_adaptation_for_positional_call(
                                function, n_args);
                        TrustedResolution trusted_resolution =
                            TrustedResolution::
                                no_trusted_handler_call_untrusted();
                        CodeObject *target_code_object =
                            function.extract()->code_object.extract();
                        if(target_code_object->trusted_handler_resolver !=
                           nullptr)
                        {
                            TrustedResolution resolution =
                                target_code_object->trusted_handler_resolver(
                                    vm, operand0_shape_key, operand1_shape_key,
                                    trusted_handler_operand_order_for(
                                        operand_order),
                                    requested_arity);
                            switch(resolution.kind)
                            {
                                case TrustedResolutionKind::
                                    NoTrustedHandlerCallUntrusted:
                                    break;

                                case TrustedResolutionKind::TrustedHandler:
                                    assert(resolution.arity == requested_arity);
                                    trusted_resolution = resolution;
                                    break;

                                case TrustedResolutionKind::
                                    KnownNotImplementedSkipMethod:
                                    index = failed_applicability_index;
                                    continue;
                            }
                        }

                        ValidityCell *operand0_lookup_validity_cell = nullptr;
                        ValidityCell *operand1_lookup_validity_cell = nullptr;
                        if(cacheability != OperatorCacheability::Uncacheable)
                        {
                            operand0_lookup_validity_cell =
                                operator_lookup_validity_cell_for_operand(
                                    thread, operand0);
                            if(cacheability ==
                               OperatorCacheability::CacheableMaybeReflected)
                            {
                                operand1_lookup_validity_cell =
                                    operator_lookup_validity_cell_for_operand(
                                        thread, operand1);
                            }
                        }

                        if(trusted_resolution.has_trusted_handler())
                        {
                            return OperatorWalkDescriptor::call_trusted_handler(
                                step.action, operand0_shape_key,
                                operand1_shape_key, trusted_resolution,
                                operand0_lookup_validity_cell,
                                operand1_lookup_validity_cell);
                        }

                        return OperatorWalkDescriptor::call_untrusted_function(
                            step.action, index + 1, operand_order,
                            operand0_shape_key, operand1_shape_key, function,
                            n_args, adaptation, has_self,
                            operand0_lookup_validity_cell,
                            operand1_lookup_validity_cell);
                    }
            }
        }

        debug_operator_table_exhausted();
    }

}  // namespace cl
