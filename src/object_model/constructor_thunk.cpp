#include "object_model/constructor_thunk.h"

#include "builtin_types/module_object.h"
#include "builtin_types/tuple.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "gc/write_barrier.h"
#include "object_model/class_object.h"
#include "runtime/exception_object.h"
#include "runtime/os_error.h"
#include "runtime/runtime_helpers.h"
#include "runtime/virtual_machine.h"
#include <optional>
#include <vector>

namespace cl
{
    static Expected<FunctionSignature> constructor_thunk_signature_drop_first(
        ThreadState *thread, FunctionSignature source_signature,
        const wchar_t *dropped_parameter_description)
    {
        FunctionSignature signature = source_signature;
        uint64_t shifted_default_mask = 0;
        bool found_default = false;
        uint32_t first_default_slot = 0;
        uint32_t source_default_span_size =
            Function::default_span_size(source_signature);
        for(uint32_t default_idx = 0; default_idx < source_default_span_size;
            ++default_idx)
        {
            if((source_signature.default_presence_mask &
                (uint64_t(1) << default_idx)) == 0)
            {
                continue;
            }
            uint32_t source_slot =
                source_signature.first_default_slot + default_idx;
            if(source_slot == 0)
            {
                continue;
            }
            uint32_t thunk_slot = source_slot - 1;
            if(!found_default)
            {
                found_default = true;
                first_default_slot = thunk_slot;
            }
            shifted_default_mask |= uint64_t(1)
                                    << (thunk_slot - first_default_slot);
        }

        --signature.n_parameters;
        --signature.n_positional_parameters;
        if(signature.n_posonly_parameters > 0)
        {
            --signature.n_posonly_parameters;
        }
        else
        {
            if(signature.n_pos_or_kw_parameters == 0)
            {
                std::wstring message = dropped_parameter_description;
                message += L" requires a parameter";
                return Expected<FunctionSignature>::raise_exception(
                    thread, L"TypeError", message.c_str());
            }
            --signature.n_pos_or_kw_parameters;
        }
        if(found_default)
        {
            signature.first_default_slot = first_default_slot;
            signature.default_presence_mask = shifted_default_mask;
        }
        else
        {
            signature.first_default_slot = 0;
            signature.default_presence_mask = 0;
        }
        return Expected<FunctionSignature>::ok(signature);
    }

    static void copy_keyword_remap_drop_first(CodeObjectBuilder &code,
                                              CodeObject *source_code)
    {
        for(size_t remap_idx = 0;
            remap_idx < source_code->function_keyword_remap.size(); ++remap_idx)
        {
            uint16_t source_parameter_idx =
                source_code->function_keyword_remap.parameter_index_at(
                    remap_idx);
            if(source_parameter_idx == 0)
            {
                continue;
            }
            code.add_keyword_binding(
                TValue<String>::from_value_assumed(
                    source_code->function_keyword_remap.name_at(remap_idx)),
                uint16_t(source_parameter_idx - 1));
        }
    }

    static Expected<FunctionSignature>
    init_only_constructor_thunk_signature(ThreadState *thread,
                                          FunctionSignature init_signature)
    {
        return constructor_thunk_signature_drop_first(thread, init_signature,
                                                      L"__init__");
    }

    static Expected<FunctionSignature>
    new_only_constructor_thunk_signature(ThreadState *thread,
                                         FunctionSignature new_signature)
    {
        return constructor_thunk_signature_drop_first(thread, new_signature,
                                                      L"__new__");
    }

    static Expected<uint32_t>
    emit_default_instance_allocation(ThreadState *thread,
                                     CodeObjectBuilder &code, ClassObject *cls,
                                     uint32_t class_const_idx)
    {
        switch(cls->instance_native_layout_id())
        {
            case NativeLayoutId::Instance:
                {
                    Shape *root = cls->get_instance_root_shape();
                    assert(root != nullptr);
                    assert(cls->get_instance_inline_slot_capacity() ==
                           root->get_inline_slot_capacity());
                    assert(native_inline_slot_capacity_is_valid(
                        NativeLayoutId::Instance,
                        root->get_inline_slot_capacity()));
                    (void)root;
                    return code.emit_create_instance_known_class(
                        0, class_const_idx);
                }
            case NativeLayoutId::List:
                return code.emit_create_list_known_class(0, class_const_idx);
            case NativeLayoutId::Exception:
                return code.emit_create_exception_known_class(0,
                                                              class_const_idx);
            case NativeLayoutId::StopIteration:
                return code.emit_create_stop_iteration_known_class(
                    0, class_const_idx);
            default:
                return Expected<uint32_t>::raise_exception(
                    thread, L"TypeError",
                    L"native instance layout requires a builtin allocator");
        }
    }

    static Expected<void> emit_bound_constructor_call(CodeObjectBuilder &code,
                                                      TValue<Function> target,
                                                      RegisterIndex first_arg)
    {
        CodeObject *target_code = target.extract()->code_object.extract();
        uint32_t code_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(target_code)));
        if(target_code->n_freevars != 0)
        {
            uint32_t function_idx =
                CL_TRY(code.allocate_constant(target.raw_value()));
            CL_TRY(code.emit_lda_constant(0, function_idx));
        }
        CL_TRY(code.emit_call_code_object(
            0, code_idx, first_arg,
            target_code->function_signature.n_parameters));
        return Expected<void>::ok();
    }

    static Expected<CodeObject *>
    make_init_only_constructor_thunk_code(ThreadState *thread, ClassObject *cls,
                                          Optional<TValue<Function>> init)
    {
        Scope *local_scope = make_internal_raw<Scope>(thread, nullptr);
        TValue<String> thunk_name(
            interned_string(thread, L"<constructor_thunk>"));
        std::optional<CodeObjectBuilder> code_storage;
        CodeObject *init_code = nullptr;
        uint32_t init_n_parameters = 0;
        bool has_init = init.has_value();

        if(has_init)
        {
            TValue<Function> init_function = init.value();
            init_code = init_function.extract()->code_object.extract();
            init_n_parameters = init_code->function_signature.n_parameters;
            if(init_n_parameters == 0 ||
               init_code->function_signature.n_positional_parameters == 0)
            {
                return Expected<CodeObject *>::raise_exception(
                    thread, L"TypeError",
                    L"__init__ requires a self parameter");
            }

            code_storage.emplace(thread, init_code->compilation_unit,
                                 init_code->get_defining_module(), local_scope,
                                 thunk_name);
            CodeObjectBuilder &code = *code_storage;
            code.function_signature() =
                CL_TRY(init_only_constructor_thunk_signature(
                    thread, init_code->function_signature));
            copy_keyword_remap_drop_first(code, init_code);
        }
        else
        {
            TValue<ModuleObject> builtins_module =
                thread->get_machine()->global_builtins_module();
            code_storage.emplace(thread, nullptr, builtins_module, local_scope,
                                 thunk_name);
            CodeObjectBuilder &code = *code_storage;
            code.n_parameters() = 0;
            code.n_positional_parameters() = 0;
            code.function_signature().n_pos_or_kw_parameters = 0;
        }

        CodeObjectBuilder &code = *code_storage;
        code.reserve_parameter_slots_and_frame_header();

        uint32_t class_const_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(cls)));
        CL_TRY(emit_default_instance_allocation(thread, code, cls,
                                                class_const_idx));
        if(!has_init)
        {
            CL_TRY(code.emit_return(0));
            return code.finalize();
        }

        {
            CodeObjectBuilder::TemporaryReg instance_reg(code);

            CL_TRY(code.emit_star(0, instance_reg[0]));

            {
                CodeObjectBuilder::TemporaryReg call_args(
                    code, init_n_parameters, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_mov(0, call_args[0], instance_reg[0]));
                for(uint32_t param_idx = 0; param_idx < code.n_parameters();
                    ++param_idx)
                {
                    CL_TRY(
                        code.emit_mov(0, call_args[param_idx + 1], param_idx));
                }

                CL_TRY(emit_bound_constructor_call(code, init.value(),
                                                   call_args[0]));
            }
            CL_TRY(code.emit_check_init_returned_none(0));
            CL_TRY(code.emit_ldar(0, instance_reg[0]));
            CL_TRY(code.emit_return(0));
        }
        return code.finalize();
    }

    // Both operands are proven by the generated thunk: the dedicated native
    // allocator produced self, and argument binding produced an exact tuple.
    [[nodiscard]] static Value
    capture_constructor_exception_args(ThreadState *thread, Value self,
                                       Value args)
    {
        barrier_store<BarrierStrategy::OwnerFirst>(
            thread, TValue<Exception>::from_value_assumed(self).extract(),
            &ExceptionObject::args, TValue<Tuple>::from_value_assumed(args));
        return Value::None();
    }

    static Expected<CodeObject *>
    make_exception_args_initializer_code(ThreadState *thread)
    {
        CodeObjectBuilder code(
            thread, nullptr, thread->get_machine()->global_builtins_module(),
            make_internal_raw<Scope>(thread, nullptr),
            interned_string(thread, L"<exception_args_initializer>"));
        code.n_parameters() = 2;
        code.n_positional_parameters() = 2;
        code.function_signature().n_pos_or_kw_parameters = 2;
        code.reserve_parameter_slots_and_frame_header();
        NativeFunctionTarget target{};
        target.fixed2 = capture_constructor_exception_args;
        uint32_t target_idx = CL_TRY(code.add_native_function_target(target));
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                        uint8_t(target_idx)));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return code.finalize();
    }

    static Expected<TValue<Function>>
    make_exception_constructor_thunk(ThreadState *thread, ClassObject *cls,
                                     TValue<Function> init)
    {
        CodeObjectBuilder code(thread, nullptr,
                               thread->get_machine()->global_builtins_module(),
                               make_internal_raw<Scope>(thread, nullptr),
                               interned_string(thread, L"<constructor_thunk>"));
        // Keep the original call shape: binding to __init__ would otherwise
        // lose which arguments were positional, including defaulted values.
        code.n_parameters() = 2;
        code.parameter_flags() = FunctionParameterFlags::HasVarArgs |
                                 FunctionParameterFlags::HasKwArgs;
        code.reserve_parameter_slots_and_frame_header();
        uint32_t class_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(cls)));
        CodeObject *args_initializer =
            CL_TRY(make_exception_args_initializer_code(thread));
        uint32_t args_initializer_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(args_initializer)));
        {
            CodeObjectBuilder::TemporaryReg instance(code);
            CL_TRY(
                emit_default_instance_allocation(thread, code, cls, class_idx));
            CL_TRY(code.emit_star(0, instance[0]));
            {
                CodeObjectBuilder::TemporaryReg args(
                    code, 2, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_mov(0, args[0], instance[0]));
                CL_TRY(code.emit_mov(0, args[1], 0));
                CL_TRY(code.emit_call_code_object(0, args_initializer_idx,
                                                  args[0], 2));
            }

            CodeObjectBuilder::TemporaryReg callable(code);
            uint32_t init_idx =
                CL_TRY(code.allocate_constant(init.raw_value()));
            CL_TRY(code.emit_lda_constant(0, init_idx));
            CL_TRY(code.emit_star(0, callable[0]));
            CodeObjectBuilder::TemporaryReg containers(code, 2);
            // Build (self, *args) using the existing exact-container
            // operations.
            CL_TRY(code.emit_create_list(0, instance[0], 1));
            CL_TRY(code.emit_star(0, containers[0]));
            CL_TRY(code.emit_ldar(0, 0));
            CL_TRY(code.emit_list_extend(0, containers[0]));
            CL_TRY(code.emit_list_to_tuple(0, containers[0]));
            CL_TRY(code.emit_mov(0, containers[1], 1));
            {
                CodeObjectBuilder::TemporaryReg outgoing(
                    code, 1, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_call_expanded(0, callable[0], containers[0],
                                               outgoing[0]));
            }
            CL_TRY(code.emit_check_init_returned_none(0));
            CL_TRY(code.emit_ldar(0, instance[0]));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> thunk_code =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(make_object_value<Function>(
            thunk_code, Optional<TValue<String>>::none()));
    }

    static Expected<CodeObject *>
    make_os_error_prepare_code(ThreadState *thread, VirtualMachine *vm)
    {
        CodeObjectBuilder code(
            thread, nullptr, vm->global_builtins_module(),
            make_internal_raw<Scope>(thread, nullptr),
            vm->get_or_create_interned_string_value(L"<os_error_prepare>"));
        code.configure_positional_function(3);
        NativeFunctionTarget target{};
        target.fixed3 = prepare_os_error_new;
        uint32_t target_idx = CL_TRY(code.add_native_function_target(target));
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic3,
                                        uint8_t(target_idx)));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return code.finalize();
    }

    static Expected<CodeObject *> make_os_error_finish_code(ThreadState *thread,
                                                            VirtualMachine *vm)
    {
        CodeObjectBuilder code(
            thread, nullptr, vm->global_builtins_module(),
            make_internal_raw<Scope>(thread, nullptr),
            vm->get_or_create_interned_string_value(L"<os_error_finish>"));
        code.configure_positional_function(2);
        NativeFunctionTarget target{};
        target.fixed2 = finish_os_error_new;
        uint32_t target_idx = CL_TRY(code.add_native_function_target(target));
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic2,
                                        uint8_t(target_idx)));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return code.finalize();
    }

    Expected<TValue<Function>> make_os_error_constructor_thunk_function(
        ThreadState *thread, VirtualMachine *vm, ClassObject *cls,
        TValue<Function> init)
    {
        CodeObjectBuilder code(thread, nullptr, vm->global_builtins_module(),
                               make_internal_raw<Scope>(thread, nullptr),
                               vm->get_or_create_interned_string_value(
                                   L"<os_error_constructor_thunk>"));
        code.n_parameters() = 2;
        code.parameter_flags() = FunctionParameterFlags::HasVarArgs |
                                 FunctionParameterFlags::HasKwArgs;
        code.reserve_parameter_slots_and_frame_header();
        uint32_t cls_idx = CL_TRY(code.allocate_constant(Value::from_oop(cls)));
        // These helpers belong to this reclaimable thunk, just like the
        // exception-args initializer. Do not allocate permanent builtin
        // wrappers here: class mutation may rebuild the constructor arbitrarily
        // often.
        CodeObject *prepare = CL_TRY(make_os_error_prepare_code(thread, vm));
        uint32_t prepare_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(prepare)));
        CodeObject *finish = CL_TRY(make_os_error_finish_code(thread, vm));
        uint32_t finish_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(finish)));
        {
            CodeObjectBuilder::TemporaryReg instance(code);
            {
                CodeObjectBuilder::TemporaryReg args(
                    code, 3, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_lda_constant(0, cls_idx));
                CL_TRY(code.emit_star(0, args[0]));
                CL_TRY(code.emit_mov(0, args[1], 0));
                CL_TRY(code.emit_mov(0, args[2], 1));
                CL_TRY(code.emit_call_code_object(0, prepare_idx, args[0], 3));
            }
            CL_TRY(code.emit_star(0, instance[0]));
            CL_TRY(code.emit_create_os_error(0, instance[0]));
            CL_TRY(code.emit_star(0, instance[0]));
            {
                CodeObjectBuilder::TemporaryReg args(
                    code, 2, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_mov(0, args[0], instance[0]));
                CL_TRY(code.emit_mov(0, args[1], 0));
                CL_TRY(code.emit_call_code_object(0, finish_idx, args[0], 2));
            }
            CodeObjectBuilder::TemporaryReg callable(code);
            uint32_t init_idx =
                CL_TRY(code.allocate_constant(init.raw_value()));
            CL_TRY(code.emit_lda_constant(0, init_idx));
            CL_TRY(code.emit_star(0, callable[0]));
            CodeObjectBuilder::TemporaryReg containers(code, 2);
            CL_TRY(code.emit_create_list(0, instance[0], 1));
            CL_TRY(code.emit_star(0, containers[0]));
            CL_TRY(code.emit_ldar(0, 0));
            CL_TRY(code.emit_list_extend(0, containers[0]));
            CL_TRY(code.emit_list_to_tuple(0, containers[0]));
            CL_TRY(code.emit_mov(0, containers[1], 1));
            {
                CodeObjectBuilder::TemporaryReg outgoing(
                    code, 1, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_call_expanded(0, callable[0], containers[0],
                                               outgoing[0]));
            }
            CL_TRY(code.emit_check_init_returned_none(0));
            CL_TRY(code.emit_ldar(0, instance[0]));
            CL_TRY(code.emit_return(0));
        }
        return Expected<TValue<Function>>::ok(make_object_value<Function>(
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize())),
            Optional<TValue<String>>::none()));
    }

    static Expected<CodeObject *>
    make_builtin_allocator_code(ThreadState *thread, VirtualMachine *vm,
                                IntrinsicFunction1 allocator)
    {
        CodeObjectBuilder code(
            thread, nullptr, vm->global_builtins_module(),
            make_internal_raw<Scope>(thread, nullptr),
            vm->get_or_create_interned_string_value(L"<builtin_allocator>"));
        code.configure_positional_function(1);
        NativeFunctionTarget target{};
        target.fixed1 = allocator;
        uint32_t idx = CL_TRY(code.add_native_function_target(target));
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic1,
                                        uint8_t(idx)));
        CL_TRY(code.emit_return_or_raise_exception(0));
        return code.finalize();
    }

    Expected<TValue<Function>> make_allocating_constructor_thunk_function(
        ThreadState *thread, VirtualMachine *vm, ClassObject *cls,
        TValue<Function> init, IntrinsicFunction1 allocator)
    {
        CodeObjectBuilder code(thread, nullptr, vm->global_builtins_module(),
                               make_internal_raw<Scope>(thread, nullptr),
                               vm->get_or_create_interned_string_value(
                                   L"<allocating_constructor_thunk>"));
        code.n_parameters() = 2;
        code.parameter_flags() = FunctionParameterFlags::HasVarArgs |
                                 FunctionParameterFlags::HasKwArgs;
        code.reserve_parameter_slots_and_frame_header();
        uint32_t cls_idx = CL_TRY(code.allocate_constant(Value::from_oop(cls)));
        CodeObject *allocate =
            CL_TRY(make_builtin_allocator_code(thread, vm, allocator));
        uint32_t allocate_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(allocate)));
        {
            CodeObjectBuilder::TemporaryReg instance(code);
            {
                CodeObjectBuilder::TemporaryReg args(
                    code, 1, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_lda_constant(0, cls_idx));
                CL_TRY(code.emit_star(0, args[0]));
                CL_TRY(code.emit_call_code_object(0, allocate_idx, args[0], 1));
            }
            CL_TRY(code.emit_star(0, instance[0]));
            CodeObjectBuilder::TemporaryReg callable(code);
            uint32_t init_idx =
                CL_TRY(code.allocate_constant(init.raw_value()));
            CL_TRY(code.emit_lda_constant(0, init_idx));
            CL_TRY(code.emit_star(0, callable[0]));
            CodeObjectBuilder::TemporaryReg containers(code, 2);
            CL_TRY(code.emit_create_list(0, instance[0], 1));
            CL_TRY(code.emit_star(0, containers[0]));
            CL_TRY(code.emit_ldar(0, 0));
            CL_TRY(code.emit_list_extend(0, containers[0]));
            CL_TRY(code.emit_list_to_tuple(0, containers[0]));
            CL_TRY(code.emit_mov(0, containers[1], 1));
            {
                CodeObjectBuilder::TemporaryReg outgoing(
                    code, 1, RegisterAlignment::CallFrame);
                CL_TRY(code.emit_call_expanded(0, callable[0], containers[0],
                                               outgoing[0]));
            }
            CL_TRY(code.emit_check_init_returned_none(0));
            CL_TRY(code.emit_ldar(0, instance[0]));
            CL_TRY(code.emit_return(0));
        }
        return Expected<TValue<Function>>::ok(make_object_value<Function>(
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize())),
            Optional<TValue<String>>::none()));
    }

    static Expected<TValue<Tuple>> make_constructor_thunk_defaults_drop_first(
        ThreadState *thread, TValue<Tuple> source_defaults,
        FunctionSignature source_signature,
        const wchar_t *source_parameter_layout_description)
    {
        uint32_t source_default_span_size =
            Function::default_span_size(source_signature);
        if(source_defaults.extract()->size() != source_default_span_size)
        {
            std::wstring message = L"unsupported ";
            message += source_parameter_layout_description;
            message += L" default parameter layout";
            return Expected<TValue<Tuple>>::raise_exception(
                thread, L"SystemError", message.c_str());
        }

        FunctionSignature thunk_signature =
            CL_TRY(constructor_thunk_signature_drop_first(
                thread, source_signature, source_parameter_layout_description));
        uint32_t thunk_default_span_size =
            Function::default_span_size(thunk_signature);
        TValue<Tuple> thunk_defaults = make_object_value<Tuple>(
            static_cast<size_t>(thunk_default_span_size));
        if(thunk_default_span_size == 0)
        {
            return Expected<TValue<Tuple>>::ok(thunk_defaults);
        }

        std::vector<Value> default_values(thunk_default_span_size,
                                          Value::None());
        for(uint32_t default_idx = 0; default_idx < source_default_span_size;
            ++default_idx)
        {
            if((source_signature.default_presence_mask &
                (uint64_t(1) << default_idx)) == 0)
            {
                continue;
            }
            uint32_t source_slot =
                source_signature.first_default_slot + default_idx;
            if(source_slot == 0)
            {
                continue;
            }
            uint32_t thunk_slot = source_slot - 1;
            uint32_t thunk_default_idx =
                thunk_slot - thunk_signature.first_default_slot;
            default_values[thunk_default_idx] =
                source_defaults.extract()->item_unchecked(default_idx);
        }

        for(uint32_t idx = 0; idx < thunk_default_span_size; ++idx)
        {
            thunk_defaults.extract()->initialize_item_unchecked(
                thread, idx, default_values[idx]);
        }
        return Expected<TValue<Tuple>>::ok(thunk_defaults);
    }

    static Expected<TValue<Tuple>>
    make_init_only_constructor_thunk_defaults(ThreadState *thread,
                                              TValue<Tuple> init_defaults,
                                              FunctionSignature init_signature)
    {
        return make_constructor_thunk_defaults_drop_first(
            thread, init_defaults, init_signature, L"__init__");
    }

    static Expected<CodeObject *>
    make_new_only_constructor_thunk_code(ThreadState *thread, ClassObject *cls,
                                         TValue<Function> new_)
    {
        CodeObject *new_code = new_.extract()->code_object.extract();
        uint32_t new_n_parameters = new_code->function_signature.n_parameters;
        if(new_n_parameters == 0 ||
           new_code->function_signature.n_positional_parameters == 0)
        {
            return Expected<CodeObject *>::raise_exception(
                thread, L"TypeError", L"__new__ requires a cls parameter");
        }

        Scope *local_scope = make_internal_raw<Scope>(thread, nullptr);
        TValue<String> thunk_name(
            interned_string(thread, L"<constructor_thunk>"));
        CodeObjectBuilder code(thread, new_code->compilation_unit,
                               new_code->get_defining_module(), local_scope,
                               thunk_name);
        code.function_signature() = CL_TRY(new_only_constructor_thunk_signature(
            thread, new_code->function_signature));
        copy_keyword_remap_drop_first(code, new_code);
        code.reserve_parameter_slots_and_frame_header();

        uint32_t class_const_idx =
            CL_TRY(code.allocate_constant(Value::from_oop(cls)));
        CL_TRY(code.emit_lda_constant(0, class_const_idx));
        {
            CodeObjectBuilder::TemporaryReg call_args(
                code, new_n_parameters, RegisterAlignment::CallFrame);
            CL_TRY(code.emit_star(0, call_args[0]));
            for(uint32_t param_idx = 0; param_idx < code.n_parameters();
                ++param_idx)
            {
                CL_TRY(code.emit_mov(0, call_args[param_idx + 1], param_idx));
            }

            CL_TRY(emit_bound_constructor_call(code, new_, call_args[0]));
        }
        CL_TRY(code.emit_return(0));
        return code.finalize();
    }

    static Expected<TValue<Tuple>>
    make_new_only_constructor_thunk_defaults(ThreadState *thread,
                                             TValue<Tuple> new_defaults,
                                             FunctionSignature new_signature)
    {
        return make_constructor_thunk_defaults_drop_first(
            thread, new_defaults, new_signature, L"__new__");
    }

    Expected<TValue<Function>> make_init_only_constructor_thunk_function(
        ThreadState *thread, ClassObject *cls, Optional<TValue<Function>> init)
    {
        if(init.has_value() &&
           (cls->instance_native_layout_id() == NativeLayoutId::Exception ||
            cls->instance_native_layout_id() == NativeLayoutId::StopIteration))
        {
            return make_exception_constructor_thunk(thread, cls, init.value());
        }
        CodeObject *code =
            CL_TRY(make_init_only_constructor_thunk_code(thread, cls, init));
        if(!init.has_value())
        {
            return Expected<TValue<Function>>::ok(
                make_object_value<Function>(TValue<CodeObject>::from_oop(code),
                                            Optional<TValue<String>>::none()));
        }

        TValue<Function> init_function = init.value();
        Optional<TValue<Tuple>> defaults =
            init_function.extract()->default_parameters.value();
        if(!defaults.has_value())
        {
            return Expected<TValue<Function>>::ok(
                make_object_value<Function>(TValue<CodeObject>::from_oop(code),
                                            Optional<TValue<String>>::none()));
        }

        FunctionSignature init_signature =
            init_function.extract()->code_object.extract()->function_signature;
        TValue<Tuple> thunk_defaults =
            CL_TRY(make_init_only_constructor_thunk_defaults(
                thread, defaults.value(), init_signature));
        if(thunk_defaults.extract()->empty())
        {
            return Expected<TValue<Function>>::ok(
                make_object_value<Function>(TValue<CodeObject>::from_oop(code),
                                            Optional<TValue<String>>::none()));
        }
        if(thunk_defaults.extract()->size() !=
           Function::default_span_size(code->function_signature))
        {
            return Expected<TValue<Function>>::raise_exception(
                thread, L"SystemError",
                L"unsupported __init__ default parameter layout");
        }
        return Expected<TValue<Function>>::ok(make_object_value<Function>(
            TValue<CodeObject>::from_oop(code),
            Optional<TValue<String>>::none(),
            Optional<TValue<Tuple>>::some(thunk_defaults)));
    }

    Expected<TValue<Function>> make_new_only_constructor_thunk_function(
        ThreadState *thread, ClassObject *cls, TValue<Function> new_)
    {
        // Exact enumerate calls have CPython's vectorcall keyword rules.
        // Keep public __new__ and subclass calls on the ordinary entry point.
        // Builtin classes are frozen, and the usual MRO validity cell still
        // owns this constructor thunk's lifetime and cache validity.
        VirtualMachine *vm = thread->get_machine();
        if(cls->instance_native_layout_id() ==
               NativeLayoutId::EnumerateIterator &&
           cls == vm->enumerate_class())
        {
            new_ = vm->enumerate_call_function();
        }
        CodeObject *code =
            CL_TRY(make_new_only_constructor_thunk_code(thread, cls, new_));
        Optional<TValue<Tuple>> defaults =
            new_.extract()->default_parameters.value();
        if(!defaults.has_value())
        {
            return Expected<TValue<Function>>::ok(
                make_object_value<Function>(TValue<CodeObject>::from_oop(code),
                                            Optional<TValue<String>>::none()));
        }

        FunctionSignature new_signature =
            new_.extract()->code_object.extract()->function_signature;
        TValue<Tuple> thunk_defaults =
            CL_TRY(make_new_only_constructor_thunk_defaults(
                thread, defaults.value(), new_signature));
        if(thunk_defaults.extract()->empty())
        {
            return Expected<TValue<Function>>::ok(
                make_object_value<Function>(TValue<CodeObject>::from_oop(code),
                                            Optional<TValue<String>>::none()));
        }
        if(thunk_defaults.extract()->size() !=
           Function::default_span_size(code->function_signature))
        {
            return Expected<TValue<Function>>::raise_exception(
                thread, L"SystemError",
                L"unsupported __new__ default parameter layout");
        }
        return Expected<TValue<Function>>::ok(make_object_value<Function>(
            TValue<CodeObject>::from_oop(code),
            Optional<TValue<String>>::none(),
            Optional<TValue<Tuple>>::some(thunk_defaults)));
    }
}  // namespace cl
