#include "runtime/thread_state.h"
#include "api/clover_entry.h"
#include "builtin_types/dict.h"
#include "builtin_types/module_object.h"
#include "bytecode/code_object.h"
#include "compiler/codegen.h"
#include "compiler/compilation_unit.h"
#include "compiler/parser.h"
#include "compiler/tokenizer.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "runtime/exception_object.h"
#include "runtime/fatal.h"
#include "runtime/interpreter.h"
#include "runtime/native_stack.h"
#include "runtime/runtime_helpers.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace cl
{
    static_assert(sizeof(Value) == 8);
    static_assert(FrameHeaderSize * sizeof(Value) == 48);
    static_assert((FrameHeaderSize * sizeof(Value)) % FrameAlignmentBytes == 0);
    static_assert(std::has_single_bit(FrameAlignmentBytes));

    constinit thread_local ThreadState *ThreadState::current_thread = nullptr;

    PublishedFrameState
    PublishedFrameState::interpreter(Value *frame_pointer,
                                     const uint8_t *resume_pc, CodeObject &code,
                                     Value accumulator_or_not_present)
    {
        PublishedFrameState record =
            native_frame(frame_pointer, Value::from_oop(&code));
        record.resume_pc = resume_pc;
        record.accumulator_or_not_present = accumulator_or_not_present;
        return record;
    }

    Value *PublishedFrameState::frame_low() const
    {
        assert(frame_pointer != nullptr);
        return active_code_object_or_not_present.get_ptr<CodeObject>()
            ->interpreter_frame_low(frame_pointer);
    }

    PendingException::PendingException()
        : object(Optional<TValue<Exception>>::none()),
          stop_iteration_value(Value::not_present())
    {
    }

    static Value *align_clover_frame_pointer_down(Value *fp)
    {
        uintptr_t address = reinterpret_cast<uintptr_t>(fp);
        address &= ~(FrameAlignmentBytes - 1);
        return reinterpret_cast<Value *>(address);
    }

    static Value *compute_clover_frame_sentinel(std::vector<Value> &stack)
    {
        Value *highest_fp_with_header =
            stack.data() + stack.size() - FrameAboveFpSlots;
        return align_clover_frame_pointer_down(highest_fp_with_header);
    }

    static void initialize_clover_frame_sentinel(Value *sentinel_fp)
    {
        sentinel_fp[FrameHeaderPreviousFpOffset] =
            encode_frame_payload_ptr(static_cast<Value *>(nullptr));
        sentinel_fp[FrameHeaderCompiledReturnPcOffset] =
            encode_frame_payload_ptr(static_cast<const uint8_t *>(nullptr));
    }

    ThreadState::ThreadState(VirtualMachine *_machine,
                             jit::CodeCache *_code_cache)
        : young_allocator_(_machine->make_young_space()), machine(_machine),
          code_cache_(_code_cache),
          safepoint_requests_(&machine->safepoint_requests()),
          stable_heap_(machine->make_stable_heap()),
          remembered_set_(machine->make_remembered_set()), stack(1024 * 1024)
    {
        assert(code_cache_ != nullptr);
        set_trace_interpreter_instructions(false);
        Value *sentinel_fp = compute_clover_frame_sentinel(stack);
        clover_frame_sentinel_ptr = sentinel_fp;
        initialize_clover_frame_sentinel(sentinel_fp);
        published_frame_ = PublishedFrameState::idle(sentinel_fp);
        refresh_class_for_native_layout_cache();
    }

    ThreadState::~ThreadState() { assert(native_roots_empty()); }

    void ThreadState::register_root(void *address)
    {
        assert(address != nullptr);
        size_t &count = registered_roots_[address];
        if(count == std::numeric_limits<size_t>::max())
            fatal("native root registration count overflow");
        ++count;
    }

    void ThreadState::unregister_root(void *address)
    {
        auto it = registered_roots_.find(address);
        assert(it != registered_roots_.end() && it->second > 0);
        if(--it->second == 0)
            registered_roots_.erase(it);
    }

    void ThreadState::refresh_class_for_native_layout_cache()
    {
        for(size_t idx = 0; idx < class_for_native_layouts.size(); ++idx)
        {
            NativeLayoutId id = static_cast<NativeLayoutId>(idx);
            cache_class_for_native_layout(id,
                                          machine->class_for_native_layout(id));
        }
        cache_exact_dict_shapes(machine->exact_dict_string_key_shape(),
                                machine->exact_dict_general_shape());
    }

    void ThreadState::cache_class_for_native_layout(NativeLayoutId id,
                                                    ClassObject *cls)
    {
        class_for_native_layouts[static_cast<size_t>(id)] = cls;
        if(cls != nullptr)
        {
            switch(id)
            {
                case NativeLayoutId::String:
                    exact_string_shape_ = cls->get_instance_root_shape();
                    break;
                case NativeLayoutId::Tuple:
                    exact_tuple_shape_ = cls->get_instance_root_shape();
                    break;
                case NativeLayoutId::List:
                    exact_list_shape_ = cls->get_instance_root_shape();
                    break;
                default:
                    break;
            }
        }
    }

    void ThreadState::publish_safepoint(const PublishedFrameState &record)
    {
        assert(record.frame_pointer != nullptr);
        assert(record.frame_pointer <= clover_frame_sentinel_ptr);
        assert(record.frame_pointer != clover_frame_sentinel_ptr ||
               record.resume_pc == nullptr);
        if(record.frame_pointer != clover_frame_sentinel_ptr)
        {
            assert(record.frame_pointer >= stack.data());
            assert(record.active_code_object_or_not_present.is_ptr());
            CodeObject *code =
                record.active_code_object_or_not_present.get_ptr<CodeObject>();
            assert(record.frame_low() >= stack.data());
            assert(record.resume_pc == nullptr ||
                   (record.resume_pc >= code->code.data() &&
                    record.resume_pc < code->code.data() + code->code.size()));
            (void)code;
        }
        published_frame_ = record;
    }

    Value ThreadState::handle_safepoint(Value accumulator, Value *fp,
                                        const uint8_t *pc,
                                        CodeObject *code_object)
    {
        machine->run_safepoint_callback_for_testing(
            this, accumulator, fp, code_object,
            code_object->offset_for_interpreted_pc(pc), published_frame_);
        service_safepoint();
        return published_frame_.accumulator_or_not_present;
    }

    class ThreadState::StackWalkScope
    {
    public:
        // Capture service_safepoint's live frame, never a constructor frame
        // that would disappear before collection starts.
        ALWAYSINLINE explicit StackWalkScope(ThreadState *thread)
            : thread_(thread)
        {
            assert(thread_->published_walk_ == nullptr);
            if(thread_->managed_entry_depth_ != 0)
            {
                walk_ = NativeStackWalk::from_native_safepoint();
                thread_->published_walk_ = &walk_;
            }
        }

        StackWalkScope(const StackWalkScope &) = delete;
        StackWalkScope &operator=(const StackWalkScope &) = delete;

        ~StackWalkScope() { thread_->published_walk_ = nullptr; }

    private:
        ThreadState *thread_;
        NativeStackWalk walk_;
    };

    void ThreadState::service_safepoint()
    {
        StackWalkScope publication(this);
        NoActiveThreadScope no_active_thread;
        machine->complete_safepoint();
    }

    Value ThreadState::run_clovervm_code_object(CodeObject *obj)
    {
        ActivationScope activation_scope(this);
        StackRoot<TValue<Function>> function(
            this, this->make_object_value<Function>(
                      TValue<CodeObject>::from_oop(obj),
                      Optional<TValue<String>>::none()));
        return call_clovervm_function_with_args(function.value(), nullptr, 0);
    }

    Value ThreadState::call_clovervm_function_with_args(
        TValue<Function> function, const Value *args, uint32_t n_args)
    {
        return call_value_positional(function.raw_value(), args, n_args);
    }

    Value ThreadState::call_value_positional(Value callable, const Value *args,
                                             uint32_t n_args)
    {
        return call_value_with_positional_arguments(
            callable, n_args, [args](uint32_t index) { return args[index]; });
    }

    Value ThreadState::call_value_positional(Value callable, uint32_t n_args,
                                             Value arg0, Value arg1)
    {
        assert(n_args <= 2);
        return call_value_with_positional_arguments(
            callable, n_args,
            [arg0, arg1](uint32_t index) { return index == 0 ? arg0 : arg1; });
    }

    void ThreadState::link_native_entry_frame(Value *fp, CodeObject *code) const
    {
        fp[FrameHeaderPreviousFpOffset] =
            encode_frame_payload_ptr(published_frame_.frame_pointer);
        fp[FrameHeaderCompiledReturnPcOffset] = Value::not_present();
        fp[FrameHeaderCodeObjectOffset] = Value::from_oop(code);
        fp[FrameHeaderSavedPcOffset] = Value::not_present();
        fp[FrameHeaderContinuationOffset] = Value::not_present();
        fp[FrameHeaderSavedOperandOffset] = Value::not_present();
    }

    void ThreadState::restore_native_caller(Value *fp)
    {
        Value *previous =
            decode_frame_payload_ptr<Value *>(fp[FrameHeaderPreviousFpOffset]);
        publish_native_frame(previous,
                             previous == clover_frame_sentinel()
                                 ? Value::not_present()
                                 : previous[FrameHeaderCodeObjectOffset]);
    }

    Value *ThreadState::clover_frame_frontier() const
    {
        Value *fp = published_frame_.frame_pointer;
        return fp == clover_frame_sentinel() ? fp
                                             : published_frame_.frame_low();
    }

    template <typename ArgumentAt>
    Value ThreadState::call_value_with_positional_arguments(
        Value callable, uint32_t n_args, ArgumentAt argument_at)
    {
        ActivationScope activation_scope(this);
        CodeObject *adapter =
            CL_TRY(machine->clover_function_entry_adapter(this, n_args));
        Value *caller_low = clover_frame_frontier();
        Value *adapter_fp = adapter->interpreter_frame_pointer(caller_low);
        link_native_entry_frame(adapter_fp, adapter);

        adapter_fp[parameter_register(0)] = callable;
        for(uint32_t arg_idx = 0; arg_idx < n_args; ++arg_idx)
        {
            adapter_fp[parameter_register(arg_idx + 1)] = argument_at(arg_idx);
        }

        return run_interpreter(adapter_fp, adapter, 0, this);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function)
    {
        return call_clovervm_function_with_args(function, nullptr, 0);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0)
    {
        Value args[] = {arg0};
        return call_clovervm_function_with_args(function, args, 1);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1)
    {
        Value args[] = {arg0, arg1};
        return call_clovervm_function_with_args(function, args, 2);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1,
                                              Value arg2)
    {
        Value args[] = {arg0, arg1, arg2};
        return call_clovervm_function_with_args(function, args, 3);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1,
                                              Value arg2, Value arg3)
    {
        Value args[] = {arg0, arg1, arg2, arg3};
        return call_clovervm_function_with_args(function, args, 4);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1,
                                              Value arg2, Value arg3,
                                              Value arg4)
    {
        Value args[] = {arg0, arg1, arg2, arg3, arg4};
        return call_clovervm_function_with_args(function, args, 5);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1,
                                              Value arg2, Value arg3,
                                              Value arg4, Value arg5)
    {
        Value args[] = {arg0, arg1, arg2, arg3, arg4, arg5};
        return call_clovervm_function_with_args(function, args, 6);
    }

    Value ThreadState::call_clovervm_function(TValue<Function> function,
                                              Value arg0, Value arg1,
                                              Value arg2, Value arg3,
                                              Value arg4, Value arg5,
                                              Value arg6)
    {
        Value args[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6};
        return call_clovervm_function_with_args(function, args, 7);
    }

    Expected<TValue<SMI>> ThreadState::hash_value(Value value)
    {
        Value result = call_clovervm_function(
            machine->hash_value_helper_function(), value);
        if(result.is_exception_marker())
        {
            return Expected<TValue<SMI>>::propagate_exception(this);
        }
        assert(result.is_smi());
        return Expected<TValue<SMI>>::ok(
            TValue<SMI>::from_value_unchecked(result));
    }

    Expected<bool> ThreadState::test_equal(Value left, Value right)
    {
        Value result = call_clovervm_function(
            machine->test_equal_helper_function(), left, right);
        if(result.is_exception_marker())
        {
            return Expected<bool>::propagate_exception(this);
        }
        assert(result.is_bool());
        return Expected<bool>::ok(result == Value::True());
    }

    Value ThreadState::call_clovervm_method_with_args(Value receiver,
                                                      TValue<String> name,
                                                      const Value *args,
                                                      uint32_t n_args)
    {
        Value callable;
        Value self;
        if(!load_method(this, receiver, name, callable, self))
        {
            return set_pending_builtin_exception_none(L"AttributeError");
        }
        if(!has_native_layout<Function>(callable))
        {
            return set_pending_builtin_exception_string(
                L"TypeError", L"object is not callable");
        }

        bool has_self = !self.is_not_present();
        uint32_t total_args = n_args + (has_self ? 1 : 0);
        if(total_args > MaxCloverFunctionEntryAdapterArgs)
        {
            return set_pending_builtin_exception_string(
                L"SystemError",
                L"unsupported Clover method call adapter arity");
        }

        Value method_args[MaxCloverFunctionEntryAdapterArgs];
        uint32_t out_idx = 0;
        if(has_self)
        {
            method_args[out_idx++] = self;
        }
        for(uint32_t arg_idx = 0; arg_idx < n_args; ++arg_idx)
        {
            method_args[out_idx++] = args[arg_idx];
        }

        return call_clovervm_function_with_args(
            TValue<Function>::from_value_assumed(callable), method_args,
            total_args);
    }

    Value ThreadState::call_clovervm_method(Value receiver, TValue<String> name)
    {
        return call_clovervm_method_with_args(receiver, name, nullptr, 0);
    }

    Value ThreadState::call_clovervm_method(Value receiver, TValue<String> name,
                                            Value arg0)
    {
        Value args[] = {arg0};
        return call_clovervm_method_with_args(receiver, name, args, 1);
    }

    Value ThreadState::call_clovervm_method(Value receiver, TValue<String> name,
                                            Value arg0, Value arg1)
    {
        Value args[] = {arg0, arg1};
        return call_clovervm_method_with_args(receiver, name, args, 2);
    }

    Value ThreadState::call_clovervm_method(Value receiver, TValue<String> name,
                                            Value arg0, Value arg1, Value arg2)
    {
        Value args[] = {arg0, arg1, arg2};
        return call_clovervm_method_with_args(receiver, name, args, 3);
    }

    Value ThreadState::set_pending_exception_string(TValue<ClassObject> type,
                                                    TValue<String> message)
    {
        return set_pending_exception_object(
            make_exception_object_with_arg(this, type, message.raw_value()));
    }

    Value ThreadState::set_pending_exception_string(TValue<ClassObject> type,
                                                    const wchar_t *message)
    {
        return set_pending_exception_object(
            make_exception_object_with_string(this, type, message));
    }

    Value ThreadState::set_pending_exception_none(TValue<ClassObject> type)
    {
        return set_pending_exception_object(
            make_exception_object_no_args(this, type));
    }

    Value
    ThreadState::set_pending_builtin_exception_string(const wchar_t *type_name,
                                                      TValue<String> message)
    {
        return set_pending_exception_string(
            TValue<ClassObject>::from_oop(class_for_builtin_name(type_name)),
            message);
    }

    Value
    ThreadState::set_pending_builtin_exception_string(const wchar_t *type_name,
                                                      const wchar_t *message)
    {
        return set_pending_builtin_exception_string(
            type_name, string_value(this, message));
    }

    Value
    ThreadState::set_pending_builtin_exception_none(const wchar_t *type_name)
    {
        return set_pending_exception_none(
            TValue<ClassObject>::from_oop(class_for_builtin_name(type_name)));
    }

    Value ThreadState::set_pending_stop_iteration_value(Value value)
    {
        pending_exception.object = Optional<TValue<Exception>>::none();
        pending_exception.stop_iteration_value = value;
        pending_exception.kind = PendingExceptionKind::StopIteration;
        return Value::exception_marker();
    }

    Shape *ThreadState::shape_of_inline_value(Value value) const
    {
        return machine->shape_for_inline_value(value);
    }

    ClassObject *ThreadState::class_for_builtin_name(const wchar_t *name) const
    {
        TValue<String> name_value =
            machine->get_or_create_interned_string_value(std::wstring(name));
        return machine->builtin_class_by_name(name_value);
    }

    ModuleObject *ThreadState::make_module_object(TValue<String> name,
                                                  Value builtins, Value doc,
                                                  Value package, Value loader,
                                                  Value spec, Value file)
    {
        return make_object_raw<ModuleObject>(this, name, builtins, doc, package,
                                             loader, spec, file);
    }

    TValue<ModuleObject> ThreadState::make_main_module(Value file)
    {
        ActivationScope activation_scope(this);

        StackRoot<TValue<String>> main_name(
            this, machine->get_or_create_interned_string_value(L"__main__"));
        StackRoot<TValue<ModuleObject>> module(
            this,
            TValue<ModuleObject>::from_oop(make_module_object(
                main_name.value(),
                machine->global_builtins_module().raw_value(), Value::None(),
                Value::None(), Value::None(), Value::None(), file)));

        Expected<void> stored = Dict::set_item(
            this, machine->imported_modules(), main_name.borrow().raw_borrow(),
            module.borrow().raw_borrow());
        assert(!stored.has_exception());
        (void)stored;
        return module.value();
    }

    Expected<CodeObject *> ThreadState::compile(const wchar_t *str,
                                                StartRule start_rule)
    {
        TValue<ModuleObject> module = make_main_module(Value::not_present());
        return compile_in_module(str, start_rule, module.extract(),
                                 LanguageMode::StandardsCompliant);
    }

    Expected<CodeObject *> ThreadState::compile(const wchar_t *str,
                                                StartRule start_rule,
                                                const wchar_t *main_file)
    {
        ActivationScope activation_scope(this);

        Value file =
            machine->get_or_create_interned_string_value(main_file).raw_value();
        TValue<ModuleObject> module = make_main_module(file);
        return compile_in_module(str, start_rule, module.extract(),
                                 LanguageMode::StandardsCompliant);
    }

    Expected<CodeObject *> ThreadState::compile_in_module(
        const wchar_t *str, StartRule start_rule, ModuleObject *module,
        LanguageMode language_mode,
        CompileContinuationInfo *compile_continuation_info)
    {
        ActivationScope activation_scope(this);

        if(compile_continuation_info != nullptr)
        {
            *compile_continuation_info = CompileContinuationInfo{};
        }
        CompilationUnit input(str);
        TokenVector tv = CL_TRY(tokenize(this, input));
        AstVector av =
            CL_TRY(parse(this, tv, start_rule, compile_continuation_info));
        ModuleResultMode result_mode = start_rule == StartRule::Interactive
                                           ? ModuleResultMode::Interactive
                                           : ModuleResultMode::File;
        return codegen_module_in_module(this, av, module, language_mode,
                                        result_mode);
    }

}  // namespace cl
