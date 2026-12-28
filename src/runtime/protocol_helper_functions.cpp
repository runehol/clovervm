#include "runtime/protocol_helper_functions.h"

#include "builtin_types/module_object.h"
#include "bytecode/bytecode.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/function.h"
#include "runtime/exception_propagation.h"
#include "runtime/method_call.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace cl
{
    Value execute_attribute_read(ThreadState &thread, Value receiver,
                                 const AttributeReadDescriptor &read)
    {
        if(!read.is_found())
        {
            return Value::not_present();
        }
        if(!read.plan.needs_getter_for_value_read())
        {
            return load_attr_from_plan(receiver, read.plan);
        }

        // Invoke the selected raw hook. The descriptor is an explicit argument
        // even when the getter itself resolves through __call__.
        DescriptorGetCall call =
            prepare_descriptor_get_call(&thread, receiver, read);
        const Value args[] = {call.descriptor, call.object, call.owner};
        return thread.call_value_positional(call.getter, args, 3);
    }

    Value call_special_method(ThreadState &thread, Value receiver,
                              TValue<String> name, Value argument,
                              MissingSpecialMethod missing)
    {
        const auto read =
            resolve_special_method_read_descriptor(&thread, receiver, name);
        Value callable;
        Value self;
        const auto target = prepare_method_call_target_from_descriptor(
            receiver, read, callable, self);
        if(target == MethodCallTargetStatus::Missing)
        {
            if(missing == MissingSpecialMethod::ReturnNotPresentOnLookupMiss)
            {
                return Value::not_present();
            }
            return thread.set_pending_builtin_exception_none(L"AttributeError");
        }
        if(target == MethodCallTargetStatus::RequiresDescriptorDispatch)
        {
            StackRoot<> retained_argument(&thread, argument);
            callable = execute_attribute_read(thread, receiver, read);
            if(callable.is_exception_marker() &&
               missing == MissingSpecialMethod::ReturnNotPresentOnLookupMiss &&
               thread.pending_exception_kind() ==
                   PendingExceptionKind::Object &&
               is_subclass_of(
                   thread.class_of_value(
                       thread.pending_exception_object().raw_value()),
                   thread.class_for_builtin_name(L"AttributeError")))
            {
                thread.clear_pending_exception();
                return Value::not_present();
            }
            CL_PROPAGATE_EXCEPTION(callable);
            argument = retained_argument.value();
        }
        const Value args[] = {self.is_not_present() ? argument : self,
                              argument};
        const uint32_t count = uint32_t(!self.is_not_present()) +
                               uint32_t(!argument.is_not_present());
        return thread.call_value_positional(callable, args, count);
    }

    Expected<void>
    execute_descriptor_mutation(ThreadState &thread,
                                const AttributeMutationPlan &plan,
                                Value receiver, Value rhs)
    {
        assert(plan.is_descriptor_set() || plan.is_descriptor_delete());
        const bool is_set = plan.is_descriptor_set();
        Value result;
        if(has_native_layout<Function>(plan.descriptor_hook))
        {
            auto hook =
                TValue<Function>::from_value_assumed(plan.descriptor_hook);
            result = is_set
                         ? thread.call_clovervm_function(hook, plan.descriptor,
                                                         receiver, rhs)
                         : thread.call_clovervm_function(hook, plan.descriptor,
                                                         receiver);
        }
        else
        {
            StackRoot<> descriptor(&thread, plan.descriptor);
            StackRoot<> receiver_root(&thread, receiver);
            StackRoot<> rhs_root(&thread, rhs);
            auto name = thread.dunder_name(is_set ? DunderName::Set
                                                  : DunderName::Delete);
            auto read = resolve_special_method_read_descriptor(
                &thread, descriptor.value(), name);
            assert(read.is_found());
            Value hook =
                execute_attribute_read(thread, descriptor.value(), read);
            if(hook.is_exception_marker())
            {
                return Expected<void>::propagate_exception(&thread);
            }
            StackRoot<> hook_root(&thread, hook);
            const Value args[] = {receiver_root.value(), rhs_root.value()};
            result = thread.call_value_positional(hook_root.value(), args,
                                                  is_set ? 2 : 1);
        }
        if(result.is_exception_marker())
        {
            return Expected<void>::propagate_exception(&thread);
        }
        return Expected<void>::ok();
    }

    Expected<TValue<Function>>
    make_hash_value_helper_function(VirtualMachine *vm)
    {
        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        TValue<String> name =
            vm->get_or_create_interned_string_value(L"<hash_value_helper>");
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, name);
        code.configure_positional_function(1);

        uint8_t hash_name_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__hash__").raw_value()));
        uint8_t type_error_idx = CL_TRY(code.allocate_constant(Value::from_oop(
            vm->get_default_thread()->class_for_builtin_name(L"TypeError"))));
        uint8_t unhashable_idx = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object is unhashable")
                .raw_value()));

        {
            CodeObjectBuilder::TemporaryReg call_args(
                code, 1, RegisterAlignment::CallFrame);
            CL_TRY(code.emit_mov(0, call_args[0], 0));
            CL_TRY(code.emit_call_special_method(0, call_args[0], hash_name_idx,
                                                 0, type_error_idx,
                                                 unhashable_idx));
        }
        CL_TRY(code.emit_unary_op(0, Bytecode::CanonicalizeHash,
                                  OperatorBytecodeFormat::Plain));
        CL_TRY(code.emit_return(0));

        return code.finalize_immortal_function(vm);
    }

    Expected<TValue<Function>>
    make_test_equal_helper_function(VirtualMachine *vm)
    {
        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        TValue<String> name =
            vm->get_or_create_interned_string_value(L"<test_equal_helper>");
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(),
                               local_scope, name);
        code.configure_positional_function(2);

        CL_TRY(code.emit_ldar(0, 1));
        CL_TRY(code.emit_operator_reg(
            0, Bytecode::TestEqual, 0,
            OperatorBytecodeFormat::WithCacheAndNotImplementedCheck));
        CL_TRY(code.emit_to_bool(0));
        CL_TRY(code.emit_return(0));

        return code.finalize_immortal_function(vm);
    }

    Expected<TValue<Function>>
    make_ordering_helper_function(VirtualMachine *vm, OrderingOp operation)
    {
        Bytecode bytecode;
        switch(operation)
        {
            case OrderingOp::Less:
                bytecode = Bytecode::TestLess;
                break;
            case OrderingOp::LessEqual:
                bytecode = Bytecode::TestLessEqual;
                break;
            case OrderingOp::Greater:
                bytecode = Bytecode::TestGreater;
                break;
            case OrderingOp::GreaterEqual:
                bytecode = Bytecode::TestGreaterEqual;
                break;
            default:
                fatal("invalid ordering helper operation");
        }
        Scope *local_scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(
            vm, nullptr, vm->global_builtins_module(), local_scope,
            vm->get_or_create_interned_string_value(L"<ordering_helper>"));
        code.configure_positional_function(2);
        CL_TRY(code.emit_ldar(0, 1));
        CL_TRY(code.emit_operator_reg(
            0, bytecode, 0,
            OperatorBytecodeFormat::WithCacheAndNotImplementedCheck));
        // Preserve arbitrary rich-comparison results without truth conversion.
        CL_TRY(code.emit_return(0));
        return code.finalize_immortal_function(vm);
    }

}  // namespace cl
