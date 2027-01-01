#include "runtime/virtual_machine.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"

#include "api/clover_entry.h"
#include "api/extension_handle.h"
#include "bootstrap/builtins.h"
#include "build_config.h"
#include "gc/remembered_set.h"
#if CLOVERVM_VERIFY_REMEMBERED_SETS
#include "gc/graph_marker.h"
#include "gc/remembered_set_verifier.h"
#endif
#include "builtin_types/bool.h"
#include "builtin_types/bytearray.h"
#include "builtin_types/bytes.h"
#include "builtin_types/dict.h"
#include "builtin_types/dict_view.h"
#include "builtin_types/ellipsis_type.h"
#include "builtin_types/enumerate.h"
#include "builtin_types/file_io.h"
#include "builtin_types/float.h"
#include "builtin_types/int.h"
#include "builtin_types/list.h"
#include "builtin_types/list_iterator.h"
#include "builtin_types/module_loader_object.h"
#include "builtin_types/module_object.h"
#include "builtin_types/module_spec_object.h"
#include "builtin_types/none_type.h"
#include "builtin_types/not_implemented_type.h"
#include "builtin_types/property.h"
#include "builtin_types/random_engine.h"
#include "builtin_types/range_iterator.h"
#include "builtin_types/slice.h"
#include "builtin_types/string_iterator.h"
#include "builtin_types/text_codec.h"
#include "builtin_types/tuple.h"
#include "builtin_types/tuple_iterator.h"
#include "builtin_types/unicode.h"
#include "builtin_types/weak_reference.h"
#include "builtin_types/zip.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "compiler/codegen.h"
#include "compiler/parser.h"
#include "gc/clover_heap_adapter.h"
#include "gc/evacuation_destinations.h"
#include "gc/evacuation_sources.h"
#include "gc/stable_spaces.h"
#include "gc/tracing_collector.h"
#include "import_system/import_system.h"
#include "import_system/module_global.h"
#include "import_system/native_extension_loader_internal.h"
#include "jit/aarch64_stubs.h"
#include "jit/code_cache.h"
#include "jit/code_cache_slab.h"
#include "jit/jit_code_object.h"
#include "jit/jit_config.h"
#include "memory/bump_heap.h"
#include "memory/managed_frame_roots.h"
#include "object_model/bound_method.h"
#include "object_model/cell.h"
#include "object_model/class_method.h"
#include "object_model/function.h"
#include "object_model/instance.h"
#include "object_model/native_function.h"
#include "object_model/shape.h"
#include "object_model/slot_dict.h"
#include "object_model/static_method.h"
#include "object_model/typed_value.h"
#include "platform/virtual_memory.h"
#include "runtime/exception_object.h"
#include "runtime/exception_propagation.h"
#include "runtime/fatal.h"
#include "runtime/machine_address_internal.h"
#include "runtime/native_stack.h"
#include "runtime/operator_walk.h"
#include "runtime/os_error.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/reference_map_table.h"
#include "runtime/thread_state.h"
#include "runtime/unicode_error.h"
#include <array>
#include <bit>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>

#include "builtins.inc"

namespace cl
{
    void VirtualMachine::register_trusted_handler_metadata(
        TrustedHandlerTarget target, TrustedHandlerMetadata metadata)
    {
        std::lock_guard<std::mutex> lock(trusted_handler_registry_mutex_);
        auto [entry, inserted] =
            trusted_handler_registry_.emplace(target, metadata);
        if(!inserted && entry->second != metadata)
        {
            fatal("conflicting trusted handler registration");
        }
    }

    std::optional<TrustedHandlerMetadata>
    VirtualMachine::trusted_handler_metadata(TrustedHandlerTarget target) const
    {
        std::lock_guard<std::mutex> lock(trusted_handler_registry_mutex_);
        auto entry = trusted_handler_registry_.find(target);
        if(entry == trusted_handler_registry_.end())
        {
            return std::nullopt;
        }
        return entry->second;
    }

    [[noreturn]] void fatal_bootstrap_python_exception(ThreadState *thread,
                                                       const char *context)
    {
        std::string message = "failed to bootstrap VM";
        if(context != nullptr && context[0] != '\0')
        {
            message += " while ";
            message += context;
        }
        message += ": ";
        message +=
            unicode::encode_utf8(format_pending_python_exception(thread));
        fatal(message);
    }

    static Value make_class_tuple(ThreadState *thread,
                                  std::initializer_list<ClassObject *> classes)
    {
        Tuple *tuple = thread->make_object_raw<Tuple>(classes.size());
        size_t idx = 0;
        for(ClassObject *cls: classes)
        {
            assert(cls != nullptr);
            tuple->initialize_item_unchecked(thread, idx++,
                                             Value::from_oop(cls));
        }
        return Value::from_oop(tuple);
    }

    static void install_module_value(VirtualMachine *vm, ModuleObject *module,
                                     const wchar_t *name, Value value)
    {
        bool installed = unwrap_bootstrap_expected(
            vm,
            module->set_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(name), value),
            "installing module binding");
        assert(installed);
        (void)installed;
    }

    static Value make_string_value(VirtualMachine *vm, const wchar_t *value)
    {
        return vm->get_or_create_interned_string_value(value).raw_value();
    }

    static Value
    make_string_tuple(VirtualMachine *vm,
                      std::initializer_list<const wchar_t *> values)
    {
        Tuple *tuple = vm->make_immortal_object_raw<Tuple>(values.size());
        size_t idx = 0;
        for(const wchar_t *value: values)
        {
            tuple->initialize_item_unchecked(vm->get_default_thread(), idx++,
                                             make_string_value(vm, value));
        }
        return Value::from_oop(tuple);
    }

    static Value make_string_list(VirtualMachine *vm,
                                  std::initializer_list<const wchar_t *> values)
    {
        List *list = vm->make_immortal_object_raw<List>();
        for(const wchar_t *value: values)
        {
            list->append(vm->get_default_thread(),
                         make_string_value(vm, value));
        }
        return Value::from_oop(list);
    }

    static Value make_version_info(VirtualMachine *vm)
    {
        Tuple *version_info = vm->make_immortal_object_raw<Tuple>(5);
        version_info->initialize_item_unchecked(vm->get_default_thread(), 0,
                                                Value::from_smi(0));
        version_info->initialize_item_unchecked(vm->get_default_thread(), 1,
                                                Value::from_smi(0));
        version_info->initialize_item_unchecked(vm->get_default_thread(), 2,
                                                Value::from_smi(0));
        version_info->initialize_item_unchecked(
            vm->get_default_thread(), 3, make_string_value(vm, L"alpha"));
        version_info->initialize_item_unchecked(vm->get_default_thread(), 4,
                                                Value::from_smi(0));
        return Value::from_oop(version_info);
    }

    static const wchar_t *sys_platform_name()
    {
#if defined(__APPLE__)
        return L"darwin";
#elif defined(__linux__)
        return L"linux";
#elif defined(_WIN32)
        return L"win32";
#else
        return L"unknown";
#endif
    }

    static const wchar_t *sys_byteorder_name()
    {
        if constexpr(std::endian::native == std::endian::little)
        {
            return L"little";
        }
        return L"big";
    }

    static void
    install_sys_static_attributes(VirtualMachine *vm, ModuleObject *sys_module,
                                  std::span<const std::wstring> argv)
    {
        if(argv.empty())
        {
            install_module_value(vm, sys_module, L"argv",
                                 make_string_list(vm, {L""}));
        }
        else
        {
            ThreadState *thread = vm->get_default_thread();
            StackRoot<TValue<List>> arguments(
                thread, thread->make_object_value<List>());
            arguments.extract()->reserve(thread, argv.size());
            for(const std::wstring &argument: argv)
            {
                arguments.extract()->append(
                    thread,
                    thread->make_object_value<String>(argument).raw_value());
            }
            install_module_value(vm, sys_module, L"argv",
                                 arguments.raw_value());
        }
        install_module_value(vm, sys_module, L"orig_argv",
                             make_string_list(vm, {L""}));
        install_module_value(vm, sys_module, L"warnoptions",
                             make_string_list(vm, {}));
        install_module_value(
            vm, sys_module, L"builtin_module_names",
            make_string_tuple(vm, {L"builtins", L"sys", L"_io", L"_random",
                                   L"_weakref", L"gc"}));
        install_module_value(vm, sys_module, L"byteorder",
                             make_string_value(vm, sys_byteorder_name()));
        install_module_value(vm, sys_module, L"copyright",
                             make_string_value(vm, L"Copyright CloverVM"));
        install_module_value(vm, sys_module, L"dont_write_bytecode",
                             Value::True());
        install_module_value(vm, sys_module, L"hexversion", Value::from_smi(0));
        install_module_value(vm, sys_module, L"maxsize",
                             Value::from_smi(value_smi_max));
        install_module_value(vm, sys_module, L"maxunicode",
                             Value::from_smi(0x10ffff));
        install_module_value(vm, sys_module, L"platform",
                             make_string_value(vm, sys_platform_name()));
        install_module_value(vm, sys_module, L"prefix",
                             make_string_value(vm, L""));
        install_module_value(vm, sys_module, L"exec_prefix",
                             make_string_value(vm, L""));
        install_module_value(vm, sys_module, L"base_prefix",
                             make_string_value(vm, L""));
        install_module_value(vm, sys_module, L"base_exec_prefix",
                             make_string_value(vm, L""));
        install_module_value(vm, sys_module, L"version",
                             make_string_value(vm, CL_SYS_VERSION_W));
        install_module_value(vm, sys_module, L"version_info",
                             make_version_info(vm));
    }

    [[nodiscard]] static Expected<TValue<SMI>>
    require_range_integer_arg(ThreadState *thread, Value arg)
    {
        return try_intlike_value_to_smi(thread, arg,
                                        L"range() arguments must be integers");
    }

    static Value builtin_range(ThreadState *thread, Value start_arg,
                               Value end_arg, Value step_arg)
    {
        Value start;
        Value stop;
        Value step;
        if(end_arg == Value::None())
        {
            start = Value::from_smi(0);
            stop = start_arg;
        }
        else
        {
            start = start_arg;
            stop = end_arg;
        }
        if(step_arg == Value::None())
        {
            step = Value::from_smi(1);
        }
        else
        {
            step = step_arg;
        }

        TValue<SMI> start_smi =
            CL_TRY(require_range_integer_arg(thread, start));
        TValue<SMI> stop_smi = CL_TRY(require_range_integer_arg(thread, stop));
        TValue<SMI> step_smi = CL_TRY(require_range_integer_arg(thread, step));
        if(step_smi.extract() == 0)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"range() arg 3 must not be zero");
        }

        return make_object_value<RangeIterator>(start_smi, stop_smi, step_smi)
            .raw_value();
    }

    static Value builtin_import(ThreadState *thread, Value name, Value globals,
                                Value locals, Value fromlist, Value level)
    {
        (void)locals;

        if(!has_native_layout<String>(name))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"__import__ name must be str");
        }

        if(!level.is_smi())
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"__import__ level must be int");
        }

        auto import_error = [thread](const wchar_t *message) {
            return thread->set_pending_builtin_exception_string(L"ImportError",
                                                                message);
        };

        auto globals_item = [thread](Value globals_arg, TValue<String> key) {
            if(has_native_layout<SlotDict>(globals_arg))
            {
                return globals_arg.get_ptr<SlotDict>()->get_item(
                    thread, key.raw_value());
            }
            if(has_native_layout<Dict>(globals_arg))
            {
                Expected<Value> result =
                    globals_arg.get_ptr<Dict>()->get_item_for_str(thread, key);
                if(result.has_exception())
                {
                    thread->clear_pending_exception();
                    return Value::not_present();
                }
                return result.value();
            }
            return Value::not_present();
        };

        auto resolve_relative_name =
            [&](Borrowed<TValue<String>> relative_name,
                int64_t relative_level) -> Optional<TValue<String>> {
            StackRoot<> retained_globals(thread, globals);
            TValue<String> package_key =
                thread->get_machine()->get_or_create_interned_string_value(
                    L"__package__");
            Value package_value =
                globals_item(retained_globals.value(), package_key);
            if(package_value.is_none() || package_value.is_not_present())
            {
                TValue<String> spec_key =
                    thread->get_machine()->get_or_create_interned_string_value(
                        L"__spec__");
                Value spec_value =
                    globals_item(retained_globals.value(), spec_key);
                package_value =
                    has_native_layout<ModuleSpecObject>(spec_value)
                        ? spec_value.get_ptr<ModuleSpecObject>()->parent.value()
                        : Value::not_present();
                if(!has_native_layout<String>(package_value))
                {
                    import_error(L"attempted relative import with no known "
                                 L"parent package");
                    return Optional<TValue<String>>::none();
                }
            }
            else if(!has_native_layout<String>(package_value))
            {
                (void)thread->set_pending_builtin_exception_string(
                    L"TypeError", L"package must be a string");
                return Optional<TValue<String>>::none();
            }

            std::wstring package = string_as_wchar_t(
                TValue<String>::from_value_assumed(package_value));
            if(package.empty())
            {
                import_error(
                    L"attempted relative import with no known parent package");
                return Optional<TValue<String>>::none();
            }

            for(int64_t level_idx = 1; level_idx < relative_level; ++level_idx)
            {
                size_t dot = package.rfind(L'.');
                if(dot == std::wstring::npos)
                {
                    import_error(
                        L"attempted relative import beyond top-level package");
                    return Optional<TValue<String>>::none();
                }
                package.resize(dot);
            }

            std::wstring tail = string_as_wchar_t(relative_name.value());
            std::wstring absolute_name = package;
            if(!tail.empty())
            {
                absolute_name += L".";
                absolute_name += tail;
            }
            return Optional<TValue<String>>::some(
                thread->get_machine()->get_or_create_interned_string_value(
                    absolute_name));
        };

        if(level.get_smi() < 0)
        {
            return import_error(L"level must be >= 0");
        }

        StackRoot<TValue<String>> module_name(
            thread, TValue<String>::from_value_assumed(name));
        StackRoot<> retained_fromlist(thread, fromlist);
        if(level.get_smi() > 0)
        {
            Optional<TValue<String>> resolved =
                resolve_relative_name(module_name.borrow(), level.get_smi());
            if(!resolved.has_value())
                return Value::exception_marker();
            module_name = resolved.value();
        }

        Value imported = import_module_absolute(thread, module_name.value());
        if(imported.is_exception_marker())
            return imported;

        // Module execution can change the contents of a list passed as
        // fromlist.
        fromlist = retained_fromlist.value();
        bool wants_leaf_module = !fromlist.is_none();
        if(has_native_layout<Tuple>(fromlist))
        {
            wants_leaf_module = !fromlist.get_ptr<Tuple>()->empty();
        }
        else if(has_native_layout<List>(fromlist))
        {
            wants_leaf_module = fromlist.get_ptr<List>()->size() != 0;
        }
        if(wants_leaf_module)
        {
            return imported;
        }

        std::wstring full_name = string_as_wchar_t(module_name.value());
        size_t dot = full_name.find(L'.');
        if(dot == std::wstring::npos)
        {
            return imported;
        }

        TValue<String> top_name =
            thread->get_machine()->get_or_create_interned_string_value(
                full_name.substr(0, dot));
        return CL_TRY(thread->get_machine()
                          ->imported_modules()
                          .extract()
                          ->get_item_for_str(thread, top_name));
    }

    static SafepointRequests *allocate_safepoint_requests()
    {
        void *storage = platform::allocate_virtual_memory(
            sizeof(SafepointRequests), alignof(SafepointRequests));
        if(!storage)
            fatal("failed to allocate safepoint requests");
        return std::construct_at(static_cast<SafepointRequests *>(storage));
    }

    void VirtualMachine::SafepointRequestsDeleter::operator()(
        SafepointRequests *requests) const noexcept
    {
        std::destroy_at(requests);
        platform::deallocate_virtual_memory(requests,
                                            sizeof(SafepointRequests));
    }

    static bool in_native_adapter_range(MachineAddress pc)
    {
        using detail::MachineAddressAccess;
        const MachineAddress begin =
            MachineAddressAccess::from_pointer(&cl_native_adapters_begin);
        const MachineAddress end =
            MachineAddressAccess::from_pointer(&cl_native_adapters_end);
        return begin <= pc && pc < end;
    }

    // Both ports place the handle cells immediately below clover_context.
    static constexpr int32_t first_extension_handle_slot =
        -int32_t(sizeof(clover_context) / sizeof(Value)) -
        int32_t(native_handle_detail::frame_handle_cell_count);

    template <size_t Arity>
    static void add_extension_map(ReferenceMapTableBuilder &builder,
                                  const char *pc, int32_t argument_base)
    {
        constexpr int32_t handles =
            native_handle_detail::frame_handle_cell_count;
        std::array<int32_t, handles + Arity> slots{};
        for(int32_t i = 0; i < handles; ++i)
            slots[i] = first_extension_handle_slot + i;
        for(int32_t i = 0; i < int32_t(Arity); ++i)
            slots[handles + i] = argument_base + i;
        if(!builder.add(detail::MachineAddressAccess::from_pointer(pc), slots))
            fatal("extension adapter reference map too large");
    }

    static ReferenceMapTable build_native_adapter_maps()
    {
        ReferenceMapTableBuilder builder;
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    add_extension_map<n>(builder, &cl_resume_interpreter_from_extension##n,    \
                         parameter_register(0));
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#if defined(__aarch64__)
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    add_extension_map<n>(builder, &cl_resume_jit_from_extension##n,            \
                         first_extension_handle_slot - n);
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#endif
        return builder.finalize();
    }

    VirtualMachine::VirtualMachine(std::span<const std::wstring> argv)
        : safepoint_requests_(allocate_safepoint_requests()),
          native_adapter_maps_(build_native_adapter_maps()),
          range_builtin(Value::None()),
          hash_value_helper_function_(Optional<TValue<Function>>::none()),
          test_equal_helper_function_(Optional<TValue<Function>>::none()),
          membership_iter_fallback_function_(
              Optional<TValue<Function>>::none()),
          membership_acquired_iterator_function_(
              Optional<TValue<Function>>::none()),
          membership_sequence_fallback_function_(
              Optional<TValue<Function>>::none()),
          native_library_handles_(std::make_unique<NativeLibraryHandleCache>())
    {
        struct BootstrapCleanup
        {
            VirtualMachine *vm;
            bool armed = true;

            ~BootstrapCleanup()
            {
                if(armed)
                {
                    vm->bytearray_snapshot_function_ =
                        Optional<TValue<Function>>::none();
                    vm->range_builtin = Value::None();
                    vm->os_error_errno_map_ = Optional<TValue<Dict>>::none();
                    vm->hash_value_helper_function_ =
                        Optional<TValue<Function>>::none();
                    vm->test_equal_helper_function_ =
                        Optional<TValue<Function>>::none();
                    vm->enumerate_call_function_ =
                        Optional<TValue<Function>>::none();
                    for(auto &helper: vm->ordering_helper_functions_)
                    {
                        helper = Optional<TValue<Function>>::none();
                    }
                    vm->membership_iter_fallback_function_ =
                        Optional<TValue<Function>>::none();
                    vm->membership_acquired_iterator_function_ =
                        Optional<TValue<Function>>::none();
                    vm->membership_sequence_fallback_function_ =
                        Optional<TValue<Function>>::none();
                    if(vm->exact_dict_general_shape_ != nullptr)
                    {
                        ThreadState::ActivationScope activation_scope(
                            vm->get_default_thread());
                        vm->exact_dict_general_shape_ = nullptr;
                    }
                    vm->global_builtins_module_ =
                        Optional<TValue<ModuleObject>>::none();
                    vm->builtin_implementation_module_ =
                        Optional<TValue<ModuleObject>>::none();
                    vm->sys_module_ = Optional<TValue<ModuleObject>>::none();
                    vm->imported_modules_ = Optional<TValue<Dict>>::none();
                    vm->retire_stable_objects();
                }
            }
        } bootstrap_cleanup{this};

        publish_reference_maps(native_adapter_maps_, nullptr);

        // make the main thread
        ThreadState *default_thread = make_new_thread();
        ThreadState::ActivationScope activation_scope(default_thread);
        initialize_builtins(argv);
        if constexpr(jit::JitTieringEnabled)
        {
            // Record failures for the compiler. Interpreter startup can
            // continue.
            (void)aarch64_stubs(*default_thread);
        }
        bootstrap_cleanup.armed = false;
    }

    char *VirtualMachine::allocate_immortal(size_t n_bytes)
    {
        const std::lock_guard<std::mutex> lock(immortal_allocator_mutex);
        if(immortal_allocator == nullptr)
        {
            immortal_allocator =
                std::make_unique<BumpHeap>(slab_pool, value_immortal_ptr_tag);
        }
        return immortal_allocator->allocate(n_bytes);
    }

    size_t VirtualMachine::immortal_bytes_reserved_for_testing()
    {
        const std::lock_guard<std::mutex> lock(immortal_allocator_mutex);
        return immortal_allocator == nullptr ? 0
                                             : immortal_allocator->bytes_used();
    }

    VirtualMachine::~VirtualMachine()
    {
        if(!threads.empty())
        {
            ThreadState::ActivationScope activation_scope(threads[0].get());
            bytearray_snapshot_function_ = Optional<TValue<Function>>::none();
            range_builtin = Value::None();
            os_error_errno_map_ = Optional<TValue<Dict>>::none();
            hash_value_helper_function_ = Optional<TValue<Function>>::none();
            test_equal_helper_function_ = Optional<TValue<Function>>::none();
            enumerate_call_function_ = Optional<TValue<Function>>::none();
            for(auto &helper: ordering_helper_functions_)
            {
                helper = Optional<TValue<Function>>::none();
            }
            membership_iter_fallback_function_ =
                Optional<TValue<Function>>::none();
            membership_acquired_iterator_function_ =
                Optional<TValue<Function>>::none();
            membership_sequence_fallback_function_ =
                Optional<TValue<Function>>::none();
            exact_dict_general_shape_ = nullptr;
            global_builtins_module_ = Optional<TValue<ModuleObject>>::none();
            builtin_implementation_module_ =
                Optional<TValue<ModuleObject>>::none();
            sys_module_ = Optional<TValue<ModuleObject>>::none();
            imported_modules_ = Optional<TValue<Dict>>::none();
            retire_stable_objects();
        }
    }

    void VirtualMachine::flush_standard_streams_for_shutdown()
    {
        ThreadState *thread = get_default_thread();
        ThreadState::ActivationScope activation_scope(thread);
        // A failed script can leave a pending exception on this dying VM.
        thread->clear_pending_exception();
        Value flush_streams =
            builtin_implementation_module().extract()->get_own_property(
                get_or_create_interned_string_value(
                    L"_clover_flush_standard_streams"));
        assert(has_native_layout<Function>(flush_streams));
        Value result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(flush_streams));
        if(result.is_exception_marker())
            thread->clear_pending_exception();
    }

    void VirtualMachine::flush_current_output_streams()
    {
        ThreadState *thread = get_default_thread();
        assert(!thread->has_pending_exception());
        Value flush_streams =
            builtin_implementation_module().extract()->get_own_property(
                get_or_create_interned_string_value(
                    L"_clover_flush_current_output_streams"));
        assert(has_native_layout<Function>(flush_streams));
        Value result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(flush_streams));
        if(result.is_exception_marker())
            thread->clear_pending_exception();
    }

    NativeLibraryHandleCache &VirtualMachine::native_library_handle_cache()
    {
        return *native_library_handles_;
    }

    Result<const jit::AArch64Stubs *, jit::JitCodeError>
    VirtualMachine::aarch64_stubs(ThreadState &thread)
    {
        assert(thread.get_machine() == this);
        // Explicit compilation is also available with ordinary tiering off.
        std::call_once(stubs_once_, [&] {
            auto stubs = std::make_unique<jit::AArch64Stubs>();
            auto result = stubs->initialize(thread);
            if(!result)
            {
                stub_error_ = result.error();
                return;
            }
            stubs_ = std::move(stubs);
        });
        using StubResult = Result<const jit::AArch64Stubs *, jit::JitCodeError>;
        if(stub_error_)
            return StubResult::error(*stub_error_);
        return StubResult::ok(stubs_.get());
    }

    jit::CodeCache *VirtualMachine::make_code_cache()
    {
        auto code_cache = std::make_unique<jit::CodeCache>(code_cache_slabs_);
        jit::CodeCache *result = code_cache.get();
        jit_code_caches.push_back(std::move(code_cache));
        return result;
    }

    const jit::JitCodeObject *
    VirtualMachine::lookup_jit_code_object(MachineAddress pc) const
    {
        const jit::CodeCacheSlab *slab = lookup_code_cache_slab(pc);
        return slab ? slab->lookup_jit_code_object(pc) : nullptr;
    }

    FrameKind classify_frame(const VirtualMachine *vm, const char *pc)
    {
        const StaticFrameKind kind = classify_frame(pc);
        if(kind != StaticFrameKind::NativeOrJit)
            return static_cast<FrameKind>(kind);

        const MachineAddress address =
            detail::MachineAddressAccess::from_pointer(pc);
        return vm->lookup_jit_code_object(address) ? FrameKind::Jit
                                                   : FrameKind::Native;
    }

    ReferenceMapLookup
    VirtualMachine::lookup_reference_map_uncached(MachineAddress pc) const
    {
        if(in_native_adapter_range(pc))
            return {native_adapter_maps_.lookup(pc), nullptr};
        const jit::JitCodeObject *code = lookup_jit_code_object(pc);
        if(!code)
            return {};
        const uint32_t *map = code->reference_maps().lookup(pc);
        if(!map)
            return {};
        return {map, code};
    }

    void VirtualMachine::publish_reference_maps(const ReferenceMapTable &table,
                                                const jit::JitCodeObject *owner)
    {
        for(const ReferenceMapEntry &entry: table.entries())
            reference_map_cache_.publish(entry.pc, {entry.map, owner});
    }

    void
    VirtualMachine::unpublish_reference_maps(const ReferenceMapTable &table,
                                             const jit::JitCodeObject *owner)
    {
        for(const ReferenceMapEntry &entry: table.entries())
            reference_map_cache_.unpublish(entry.pc, {entry.map, owner});
    }

    BumpSpace &VirtualMachine::make_young_space()
    {
        return *young_spaces.emplace_back(std::make_unique<BumpSpace>(
            slab_pool, value_collectible_ptr_tag,
            &collection_policy_.nursery_pressure()));
    }

    StableHeap *VirtualMachine::make_stable_heap()
    {
        return stable_heaps
            .emplace_back(std::make_unique<StableHeap>(
                slab_pool, &collection_policy_.stable_pressure()))
            .get();
    }

    gc::RememberedSet *VirtualMachine::make_remembered_set()
    {
        return remembered_sets_
            .emplace_back(std::make_unique<gc::RememberedSet>())
            .get();
    }

    void VirtualMachine::record_new_immortal_owner(HeapObject *owner)
    {
        // Constructors can allocate recursively. Reacquire only for
        // publication.
        const std::lock_guard<std::mutex> lock(immortal_allocator_mutex);
        immortal_remembered_set_->record_new_owner(owner);
    }

    void VirtualMachine::reset_remembered_sets()
    {
        visit_remembered_sets([](gc::RememberedSet &set) { set.reset(); });
    }

    std::vector<StableHeap *> VirtualMachine::stable_heap_inventory() const
    {
        std::vector<StableHeap *> heaps;
        heaps.reserve(stable_heaps.size());
        for(const auto &heap: stable_heaps)
            heaps.push_back(heap.get());
        return heaps;
    }

    void VirtualMachine::retire_stable_objects()
    {
        reset_remembered_sets();
        // No survivors at shutdown. Only invoke native destruction.
        gc::StableSpaces spaces(stable_heap_inventory());
        spaces.sweep(
            [this](char *slot) { gc::destroy_stable_object(this, slot); });
    }

    ThreadState *VirtualMachine::make_new_thread()
    {
        auto thread = std::unique_ptr<ThreadState>(
            new ThreadState(this, make_code_cache()));
        return threads.emplace_back(std::move(thread)).get();
    }

    void VirtualMachine::pop_thread_for_testing()
    {
        assert(threads.size() > 1);
        assert(threads.back().get() != ThreadState::get_active_or_null());
        assert(threads.back()->native_roots_empty());
        threads.pop_back();
    }

    template <typename Visitor>
    void VirtualMachine::visit_collection_roots(Visitor &&add_root)
    {
        for(const auto &thread: threads)
        {
            if(const NativeStackWalk *walk = thread->published_walk())
                visit_native_stack_root_slots(*thread, *walk, add_root);
            thread->visit_native_root_slots(add_root);
            thread->visit_persistent_root_slots(add_root);
        }
        visit_persistent_root_slots(add_root);
        // Canonical classes are immortal, so a temporary root cell suffices.
        for_each_builtin_class(
            [&](ClassObject *cls) { add_root(HeapReferenceSlot(&cls)); });
    }

#if CLOVERVM_VERIFY_REMEMBERED_SETS
    void VirtualMachine::verify_remembered_sets()
    {
        gc::RememberedSetVerifier verifier;
        visit_remembered_sets([&](const gc::RememberedSet &set) {
            verifier.add_remembered_set(set);
        });
        gc::GraphMarker marker(verifier);
        visit_collection_roots(
            [&](HeapReferenceSlot slot) { marker.add_root(slot); });
        marker.drain();
    }
#endif

    void
    VirtualMachine::observe_collection(const gc::CloverHeapAdapter &adapter,
                                       CollectionClock::time_point &start)
    {
        if(!safepoint_trace_observer_for_testing_)
            return;
        auto before = CollectionClock::now();
        safepoint_trace_observer_for_testing_(
            safepoint_trace_context_for_testing_, adapter);
        start += CollectionClock::now() - before;
    }

    void VirtualMachine::reset_young_spaces()
    {
        for(const auto &thread: threads)
            thread->young_allocator_.reset_after_collection();
        for(const auto &space: young_spaces)
            if(space->is_retired())
                space->release_retired_slabs();
    }

    void
    VirtualMachine::run_minor_collection(CollectionClock::time_point &start)
    {
        {
            std::vector<gc::EvacuationSource> spaces;
            spaces.reserve(young_spaces.size());
            for(const auto &young: young_spaces)
                spaces.push_back({young.get(), HeapGenerationState::Young});

            // The current old heap receives survivors and is never a source.
            gc::EvacuationSources sources(spaces);
            gc::EvacuationDestinations destinations(old_heap,
                                                    *stable_heaps.front());
            auto placement = [](HeapObject *) {
                return gc::CopyDestination::Old;
            };
            gc::CloverHeapAdapter adapter(
                nullptr, gc::CloverHeapAdapter::Evacuation{
                             sources, destinations, placement});
            gc::TracingCollector collector(adapter);
            visit_collection_roots(
                [&](HeapReferenceSlot slot) { collector.add_root(slot); });
            visit_remembered_sets([&](const gc::RememberedSet &set) {
                set.for_each_owner([&](HeapObject *owner) {
                    collector.add_remembered_owner(owner);
                });
            });
            collector.finish();
            // Strong closure and weak repair have consumed every young edge.
            reset_remembered_sets();
            observe_collection(adapter, start);
        }
        reset_young_spaces();
    }

    void VirtualMachine::run_full_collection(gc::CollectionSample &sample,
                                             CollectionClock::time_point &start)
    {
        gc::StableSpaces selected(stable_heap_inventory());
        BumpHeap next_old(slab_pool, value_collectible_ptr_tag);
        {
            std::vector<gc::EvacuationSource> spaces;
            spaces.reserve(young_spaces.size() + 1);
            for(const auto &young: young_spaces)
                spaces.push_back({young.get(), HeapGenerationState::Young});
            spaces.push_back({&old_heap.space(), HeapGenerationState::Old});
            gc::EvacuationSources sources(spaces);
            gc::EvacuationDestinations destinations(
                next_old, *stable_heaps.front(), &sample.promoted_bytes);
            auto placement = [](HeapObject *) {
                return gc::CopyDestination::Old;
            };
            gc::CloverHeapAdapter adapter(
                &selected, gc::CloverHeapAdapter::Evacuation{
                               sources, destinations, placement});
            // The first root can forward a recorded owner.
            reset_remembered_sets();
            gc::TracingCollector collector(adapter);
            visit_collection_roots(
                [&](HeapReferenceSlot slot) { collector.add_root(slot); });
            collector.finish();
            observe_collection(adapter, start);
            selected.sweep(
                [this](char *slot) { gc::destroy_stable_object(this, slot); });
        }

        // The source flags are clear and all source borrows have ended.
        // Size the spare destination before returning the source slabs.
        slab_pool.set_full_collection_cache_target(
            next_old.ordinary_slab_count());
        old_heap = std::move(next_old);
        reset_young_spaces();
    }

    void VirtualMachine::request_collection(CollectionKind kind)
    {
        switch(kind)
        {
            case CollectionKind::Minor:
                safepoint_requests_->request(
                    SafepointAction::ExplicitMinorCollection);
                break;
            case CollectionKind::Full:
                safepoint_requests_->request(
                    SafepointAction::ExplicitFullCollection);
                break;
        }
    }

    void VirtualMachine::collect(CollectionKind kind)
    {
        using std::chrono::duration_cast;
        using std::chrono::nanoseconds;
        gc::CollectionSample sample{kind};
        sample.mutator_duration =
            duration_cast<nanoseconds>(CollectionClock::now() - mutator_start_);
        // Closed extents include all allocations from retired threads.
        for(const auto &space: young_spaces)
            sample.young_allocated_bytes += space->accounted_bytes();
        for(const auto &thread: threads)
            sample.young_allocated_bytes +=
                thread->young_allocator_.active_bytes();
        for(const auto &heap: stable_heaps)
            sample.stable_allocated_bytes += heap->allocated_bytes();
        sample.stable_allocated_bytes -=
            collection_statistics().total.stable_allocated_bytes;

#if CLOVERVM_VERIFY_REMEMBERED_SETS
        // Inspect the original graph outside the measured collector interval.
        verify_remembered_sets();
#endif
        auto start = CollectionClock::now();
        if(kind == CollectionKind::Minor)
        {
            auto before = old_heap.bytes_used();
            run_minor_collection(start);
            sample.promoted_bytes = old_heap.bytes_used() - before;
        }
        else
        {
            assert(kind == CollectionKind::Full);
            run_full_collection(sample, start);
            sample.old_copied_bytes =
                old_heap.bytes_used() - sample.promoted_bytes;
        }
        sample.collection_duration =
            duration_cast<nanoseconds>(CollectionClock::now() - start);
        sample.old_bytes_after = old_heap.bytes_used();
        for(const auto &heap: stable_heaps)
            sample.stable_bytes_after += heap->bytes_used();
        collection_policy_.completed(sample);
        mutator_start_ = CollectionClock::now();
    }

    void VirtualMachine::complete_safepoint()
    {
        auto kind = collection_policy_.select(*safepoint_requests_);
        // Consume this poll's reasons before any new requests can be posted.
        clear_safepoint_request();
        if(kind)
            collect(*kind);
        if(forced_safepoint_action_)
        {
            safepoint_requests_->request(*forced_safepoint_action_);
        }
    }

    Borrowed<TValue<ModuleObject>> VirtualMachine::sys_module() const
    {
        return sys_module_.borrow().unwrap();
    }

    Borrowed<TValue<Dict>> VirtualMachine::imported_modules() const
    {
        return imported_modules_.borrow().unwrap();
    }

    Expected<CodeObject *>
    VirtualMachine::clover_function_entry_adapter(ThreadState *thread,
                                                  uint32_t n_args)
    {
        if(n_args >= clover_function_entry_adapters.size())
        {
            return Expected<CodeObject *>::raise_exception(
                thread, L"SystemError",
                L"unsupported Clover function entry adapter arity");
        }
        CodeObject *&adapter = clover_function_entry_adapters[n_args];
        if(adapter == nullptr)
        {
            adapter = CL_TRY(make_clover_function_entry_adapter_code_object(
                thread, this, n_args));
        }
        return Expected<CodeObject *>::ok(adapter);
    }

    Expected<CodeObject *> VirtualMachine::native_module_initializer_layout()
    {
        if(native_module_initializer_layout_ == nullptr)
        {
            CodeObjectBuilder builder(this, nullptr, global_builtins_module(),
                                      nullptr,
                                      get_or_create_interned_string_value(
                                          L"<native_module_initializer>"));
            builder.n_parameters() = 1;
            builder.n_positional_parameters() = 1;
            builder.function_signature().n_pos_or_kw_parameters = 1;
            {
                CodeObjectBuilder::TemporaryReg handle_cells(
                    builder, native_handle_detail::frame_handle_cell_count);
            }
            // The loader initializes the frame directly and never dispatches
            // it.
            native_module_initializer_layout_ = CL_TRY(builder.finalize());
        }
        return Expected<CodeObject *>::ok(native_module_initializer_layout_);
    }

    void VirtualMachine::install_native_layout_mappings(
        const BuiltinClassDefinition &definition)
    {
        assert(definition.cls != nullptr);
        for(size_t idx = 0; idx < definition.native_layout_id_count; ++idx)
        {
            NativeLayoutId native_layout_id = definition.native_layout_ids[idx];
            assert(native_layout_id != NativeLayoutId::Invalid);
            assert(static_cast<size_t>(native_layout_id) < NativeLayoutCount);
            assert(class_for_native_layouts[static_cast<size_t>(
                       native_layout_id)] == nullptr);
            class_for_native_layouts[static_cast<size_t>(native_layout_id)] =
                definition.cls;
            for(const std::unique_ptr<ThreadState> &thread: threads)
            {
                thread->cache_class_for_native_layout(native_layout_id,
                                                      definition.cls);
            }
        }
    }

    void VirtualMachine::install_exact_dict_shapes(ClassObject *cls,
                                                   Shape *string_key_shape,
                                                   Shape *general_shape)
    {
        assert(cls != nullptr);
        assert(string_key_shape != nullptr);
        assert(general_shape != nullptr);
        assert(string_key_shape->get_class() == cls);
        assert(general_shape->get_class() == cls);
        assert(string_key_shape != general_shape);
        exact_dict_string_key_shape_ = string_key_shape;
        exact_dict_general_shape_ = general_shape;
        for(const std::unique_ptr<ThreadState> &thread: threads)
        {
            thread->cache_exact_dict_shapes(string_key_shape, general_shape);
        }
    }

    void VirtualMachine::install_bootstrap_string_class()
    {
        str_class_ = class_for_native_layout(NativeLayoutId::String);
        assert(str_class_ != nullptr);
        str_instance_root_shape_ = str_class_->get_instance_root_shape();
        assert(str_instance_root_shape_ != nullptr);

        ClassObject *cls = str_class_;
        ThreadState *thread = get_default_thread();
        interned_strings.for_each_raw([cls, thread](String *string) {
            if(!string->Object::is_class_bootstrapped())
            {
                string->install_bootstrap_class(thread, cls);
            }
        });
    }

    void VirtualMachine::initialize_operator_dispatch_tables()
    {
        assert(str_class_ != nullptr);
        assert(str_instance_root_shape_ != nullptr);

        String *dunder_eq = get_or_create_interned_string_raw(L"__eq__");
        String *dunder_ne = get_or_create_interned_string_raw(L"__ne__");
        String *dunder_lt = get_or_create_interned_string_raw(L"__lt__");
        String *dunder_le = get_or_create_interned_string_raw(L"__le__");
        String *dunder_gt = get_or_create_interned_string_raw(L"__gt__");
        String *dunder_ge = get_or_create_interned_string_raw(L"__ge__");
        String *dunder_add = get_or_create_interned_string_raw(L"__add__");
        String *dunder_radd = get_or_create_interned_string_raw(L"__radd__");
        String *dunder_sub = get_or_create_interned_string_raw(L"__sub__");
        String *dunder_rsub = get_or_create_interned_string_raw(L"__rsub__");
        String *dunder_mul = get_or_create_interned_string_raw(L"__mul__");
        String *dunder_rmul = get_or_create_interned_string_raw(L"__rmul__");
        String *dunder_matmul =
            get_or_create_interned_string_raw(L"__matmul__");
        String *dunder_rmatmul =
            get_or_create_interned_string_raw(L"__rmatmul__");
        String *dunder_pow = get_or_create_interned_string_raw(L"__pow__");
        String *dunder_rpow = get_or_create_interned_string_raw(L"__rpow__");
        String *dunder_truediv =
            get_or_create_interned_string_raw(L"__truediv__");
        String *dunder_rtruediv =
            get_or_create_interned_string_raw(L"__rtruediv__");
        String *dunder_floordiv =
            get_or_create_interned_string_raw(L"__floordiv__");
        String *dunder_rfloordiv =
            get_or_create_interned_string_raw(L"__rfloordiv__");
        String *dunder_mod = get_or_create_interned_string_raw(L"__mod__");
        String *dunder_rmod = get_or_create_interned_string_raw(L"__rmod__");
        String *dunder_lshift =
            get_or_create_interned_string_raw(L"__lshift__");
        String *dunder_rlshift =
            get_or_create_interned_string_raw(L"__rlshift__");
        String *dunder_rshift =
            get_or_create_interned_string_raw(L"__rshift__");
        String *dunder_rrshift =
            get_or_create_interned_string_raw(L"__rrshift__");
        String *dunder_and = get_or_create_interned_string_raw(L"__and__");
        String *dunder_rand = get_or_create_interned_string_raw(L"__rand__");
        String *dunder_xor = get_or_create_interned_string_raw(L"__xor__");
        String *dunder_rxor = get_or_create_interned_string_raw(L"__rxor__");
        String *dunder_or = get_or_create_interned_string_raw(L"__or__");
        String *dunder_ror = get_or_create_interned_string_raw(L"__ror__");
        String *dunder_neg = get_or_create_interned_string_raw(L"__neg__");
        String *dunder_pos = get_or_create_interned_string_raw(L"__pos__");
        String *dunder_invert =
            get_or_create_interned_string_raw(L"__invert__");
        String *dunder_iter = dunder_name(DunderName::Iter).extract();
        String *dunder_getitem =
            get_or_create_interned_string_raw(L"__getitem__");
        String *dunder_setitem =
            get_or_create_interned_string_raw(L"__setitem__");
        String *dunder_delitem =
            get_or_create_interned_string_raw(L"__delitem__");
        String *dunder_contains =
            get_or_create_interned_string_raw(L"__contains__");

        auto install_binary_arithmetic_operator_table =
            [this](OperatorDispatchTableId table_id, String *normal_dunder,
                   String *reflected_dunder, String *inplace_dunder) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps = {{
                    OperatorStep::call_binary(
                        inplace_dunder,
                        OperatorStepApplicability::IfMethodFound),
                    OperatorStep::call_binary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::
                            IfArithmeticReflectedPriority,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing, 2),
                    OperatorStep::call_binary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::raise_unsupported(),
                    OperatorStep::call_binary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::call_binary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::
                            IfMethodFoundAndOperands01TypesDiffer,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::raise_unsupported(),
                }};

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data() + 1, 6};
                operator_dispatch_tables_[static_cast<size_t>(table_id) + 1] =
                    OperatorDispatchTable{steps.data(), 7};
            };

        auto install_ternary_arithmetic_operator_table =
            [this](OperatorDispatchTableId table_id, String *normal_dunder,
                   String *reflected_dunder) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps = {{
                    OperatorStep::call_ternary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::
                            IfArithmeticReflectedPriority,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing, 2),
                    OperatorStep::call_ternary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::raise_unsupported(),
                    OperatorStep::call_ternary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::call_ternary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::
                            IfMethodFoundAndOperands01TypesDiffer,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::raise_unsupported(),
                }};

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(), 6};
            };

        register_truthiness_dispatch_handlers(*this);
        auto &truth_steps = operator_dispatch_steps_[static_cast<size_t>(
            OperatorDispatchTableId::Truthiness)];
        truth_steps[0] = OperatorStep::call_unary(
            get_or_create_interned_string_raw(L"__bool__"),
            OperatorStepApplicability::IfMethodFound, 0, TruthResultKind::Bool,
            OperatorBindingErrorPolicy::AttributeErrorAsMissing);
        truth_steps[1] = OperatorStep::call_unary(
            get_or_create_interned_string_raw(L"__len__"),
            OperatorStepApplicability::IfMethodFound, 0,
            TruthResultKind::Length);
        truth_steps[2] =
            OperatorStep{nullptr, OperatorStepAction::TruthDefaultTrue,
                         OperatorStepApplicability::Always};
        operator_dispatch_tables_[static_cast<size_t>(
            OperatorDispatchTableId::Truthiness)] =
            OperatorDispatchTable{truth_steps.data(), 3};

        auto install_unary_operator_table =
            [this](OperatorDispatchTableId table_id, String *dunder) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps[0] = OperatorStep::call_unary(
                    dunder, OperatorStepApplicability::IfMethodFound);
                steps[1] = OperatorStep::raise_unsupported();

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(), 2};
            };

        auto install_receiver_binary_operator_table =
            [this](OperatorDispatchTableId table_id, String *dunder) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps[0] = OperatorStep::call_binary(
                    dunder, OperatorStepApplicability::IfMethodFound);
                steps[1] = OperatorStep::raise_unsupported();

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(), 2};
            };

        auto install_receiver_ternary_operator_table =
            [this](OperatorDispatchTableId table_id, String *dunder) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps[0] = OperatorStep::call_ternary(
                    dunder, OperatorStepApplicability::IfMethodFound);
                steps[1] = OperatorStep::raise_unsupported();

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(), 2};
            };

        auto install_membership_operator_table =
            [this](OperatorDispatchTableId table_id, String *dunder,
                   String *dunder_iter, String *dunder_getitem) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps[0] = OperatorStep::call_binary(
                    dunder, OperatorStepApplicability::IfMethodFound,
                    OperatorBindingErrorPolicy::AttributeErrorAsMissing);
                steps[1] =
                    OperatorStep::call_iter_membership_fallback(dunder_iter);
                steps[2] = OperatorStep::call_sequence_membership_fallback(
                    dunder_getitem);
                steps[3] = OperatorStep::raise_unsupported();

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(), 4};
            };

        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Add, dunder_add, dunder_radd,
            get_or_create_interned_string_raw(L"__iadd__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Sub, dunder_sub, dunder_rsub,
            get_or_create_interned_string_raw(L"__isub__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Mul, dunder_mul, dunder_rmul,
            get_or_create_interned_string_raw(L"__imul__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::MatMul, dunder_matmul, dunder_rmatmul,
            get_or_create_interned_string_raw(L"__imatmul__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::BinaryPow, dunder_pow, dunder_rpow,
            get_or_create_interned_string_raw(L"__ipow__"));
        install_ternary_arithmetic_operator_table(
            OperatorDispatchTableId::TernaryPow, dunder_pow, dunder_rpow);
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::TrueDiv, dunder_truediv, dunder_rtruediv,
            get_or_create_interned_string_raw(L"__itruediv__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::FloorDiv, dunder_floordiv,
            dunder_rfloordiv,
            get_or_create_interned_string_raw(L"__ifloordiv__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Mod, dunder_mod, dunder_rmod,
            get_or_create_interned_string_raw(L"__imod__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::LShift, dunder_lshift, dunder_rlshift,
            get_or_create_interned_string_raw(L"__ilshift__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::RShift, dunder_rshift, dunder_rrshift,
            get_or_create_interned_string_raw(L"__irshift__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::And, dunder_and, dunder_rand,
            get_or_create_interned_string_raw(L"__iand__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Xor, dunder_xor, dunder_rxor,
            get_or_create_interned_string_raw(L"__ixor__"));
        install_binary_arithmetic_operator_table(
            OperatorDispatchTableId::Or, dunder_or, dunder_ror,
            get_or_create_interned_string_raw(L"__ior__"));
        install_unary_operator_table(OperatorDispatchTableId::Neg, dunder_neg);
        install_unary_operator_table(OperatorDispatchTableId::Pos, dunder_pos);
        install_unary_operator_table(OperatorDispatchTableId::Invert,
                                     dunder_invert);
        install_receiver_binary_operator_table(OperatorDispatchTableId::GetItem,
                                               dunder_getitem);
        install_receiver_ternary_operator_table(
            OperatorDispatchTableId::SetItem, dunder_setitem);
        install_receiver_binary_operator_table(OperatorDispatchTableId::DelItem,
                                               dunder_delitem);
        install_membership_operator_table(OperatorDispatchTableId::Contains,
                                          dunder_contains, dunder_iter,
                                          dunder_getitem);

        auto install_rich_compare_table =
            [this](OperatorDispatchTableId table_id, String *normal_dunder,
                   String *reflected_dunder, OperatorStep fallback) {
                auto &steps =
                    operator_dispatch_steps_[static_cast<size_t>(table_id)];
                steps = {{
                    OperatorStep::call_binary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::
                            IfRichComparisonReflectedPriority,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing, 2),
                    OperatorStep::call_binary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    fallback,
                    OperatorStep::call_binary(
                        normal_dunder, OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    OperatorStep::call_binary_reflected(
                        reflected_dunder,
                        OperatorStepApplicability::IfMethodFound,
                        OperatorBindingErrorPolicy::AttributeErrorAsMissing),
                    fallback,
                }};

                operator_dispatch_tables_[static_cast<size_t>(table_id)] =
                    OperatorDispatchTable{steps.data(),
                                          static_cast<uint8_t>(steps.size())};
            };

        install_rich_compare_table(OperatorDispatchTableId::CompareEq,
                                   dunder_eq, dunder_eq,
                                   OperatorStep::identity_eq());
        install_rich_compare_table(OperatorDispatchTableId::CompareNe,
                                   dunder_ne, dunder_ne,
                                   OperatorStep::identity_ne());
        install_rich_compare_table(OperatorDispatchTableId::CompareLt,
                                   dunder_lt, dunder_gt,
                                   OperatorStep::raise_ordering());
        install_rich_compare_table(OperatorDispatchTableId::CompareLe,
                                   dunder_le, dunder_ge,
                                   OperatorStep::raise_ordering());
        install_rich_compare_table(OperatorDispatchTableId::CompareGt,
                                   dunder_gt, dunder_lt,
                                   OperatorStep::raise_ordering());
        install_rich_compare_table(OperatorDispatchTableId::CompareGe,
                                   dunder_ge, dunder_le,
                                   OperatorStep::raise_ordering());
    }

    static void install_bootstrap_tuple_class_on_value(ThreadState *thread,
                                                       Value value,
                                                       ClassObject *tuple_class)
    {
        assert(has_native_layout<Tuple>(value));
        Object *object = value.get_ptr<Object>();
        if(!object->is_class_bootstrapped())
        {
            object->install_bootstrap_class(thread, tuple_class);
        }
        if(object->get_shape() == nullptr)
        {
            object->set_shape(thread, tuple_class->get_instance_root_shape());
        }
    }

    void VirtualMachine::install_bootstrap_tuple_class(
        const std::vector<BuiltinClassDefinition> &builtin_classes)
    {
        ClassObject *tuple = tuple_class();
        assert(tuple != nullptr);
        ThreadState *thread = get_default_thread();

        for(const BuiltinClassDefinition &definition: builtin_classes)
        {
            ClassObject *cls = definition.cls;
            install_bootstrap_tuple_class_on_value(
                thread,
                cls->read_storage_location(
                    StorageLocation{ClassObject::class_metadata_slot_bases,
                                    StorageKind::Inline}),
                tuple);
            install_bootstrap_tuple_class_on_value(
                thread,
                cls->read_storage_location(StorageLocation{
                    ClassObject::class_metadata_slot_mro, StorageKind::Inline}),
                tuple);
        }
    }

    std::vector<BuiltinClassDefinition>
    VirtualMachine::initialize_builtin_types()
    {
        std::vector<BuiltinClassDefinition> builtin_classes;
        auto register_builtin_class = [&](BuiltinClassDefinition definition) {
            install_native_layout_mappings(definition);
            bool inserted = builtin_classes_by_name_
                                .emplace(definition.cls->get_name().extract(),
                                         definition.cls)
                                .second;
            assert(inserted);
            (void)inserted;
            builtin_classes.push_back(definition);
        };

        // __class__ is needed while building type.
        // install_bootstrap_string_class attaches str to all early interned
        // strings once it exists.
        constexpr std::array spellings{
            L"__get__",   L"__set__",    L"__delete__", L"__set_name__",
            L"__new__",   L"__init__",   L"__call__",   L"__str__",
            L"__repr__",  L"__bytes__",  L"__iter__",   L"__next__",
            L"__class__", L"__context__"};
        static_assert(spellings.size() ==
                      static_cast<size_t>(DunderName::Count));
        for(size_t i = 0; i < spellings.size(); ++i)
        {
            dunder_names_[i] = get_or_create_interned_string_raw(spellings[i]);
        }

        BuiltinClassDefinition type_definition = make_type_class(this);
        type_class_ = type_definition.cls;
        register_builtin_class(type_definition);

        register_builtin_class(make_object_class(this));
        register_builtin_class(make_str_class(this));
        install_bootstrap_string_class();
        initialize_operator_dispatch_tables();
        register_builtin_class(make_tuple_class(this));

        ClassObject *type = type_class();
        assert(type != nullptr);
        ClassObject *object = object_class();
        assert(object != nullptr);
        ClassObject *str = str_class();
        assert(str != nullptr);
        ClassObject *tuple = tuple_class();
        assert(tuple != nullptr);

        ThreadState *thread = get_default_thread();
        object->install_bootstrap_inheritance(
            thread, make_class_tuple(thread, {}),
            make_class_tuple(thread, {object}));
        type->install_bootstrap_inheritance(
            thread, make_class_tuple(thread, {object}),
            make_class_tuple(thread, {type, object}));
        str->install_bootstrap_inheritance(
            thread, make_class_tuple(thread, {object}),
            make_class_tuple(thread, {str, object}));
        tuple->install_bootstrap_inheritance(
            thread, make_class_tuple(thread, {object}),
            make_class_tuple(thread, {tuple, object}));

        install_bootstrap_tuple_class(builtin_classes);
        BuiltinClassDefinition int_definition = make_int_class(this);
        int_class_ = int_definition.cls;
        register_builtin_class(int_definition);
        DescriptorFlags inline_class_flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot) |
            descriptor_flag(DescriptorFlag::SpecialRead) |
            descriptor_flag(DescriptorFlag::SpecialMutate);
        smi_shape_ = Shape::make_immortal_root_with_single_descriptor(
            this, TValue<ClassObject>::from_oop(int_class_),
            dunder_name(DunderName::Class),
            DescriptorInfo::make(StorageLocation::not_found(),
                                 inline_class_flags,
                                 DescriptorSpecialKind::ShapeClass),
            0, 0, immutable_shape_flags());
        BuiltinClassDefinition bool_definition =
            make_bool_class(this, int_class_);
        bool_class_ = bool_definition.cls;
        register_builtin_class(bool_definition);
        bool_shape_ = Shape::make_immortal_root_with_single_descriptor(
            this, TValue<ClassObject>::from_oop(bool_class_),
            dunder_name(DunderName::Class),
            DescriptorInfo::make(StorageLocation::not_found(),
                                 inline_class_flags,
                                 DescriptorSpecialKind::ShapeClass),
            0, 0, immutable_shape_flags());
        BuiltinClassDefinition none_type_definition =
            make_none_type_class(this);
        none_type_class_ = none_type_definition.cls;
        register_builtin_class(none_type_definition);
        none_shape_ = Shape::make_immortal_root_with_single_descriptor(
            this, TValue<ClassObject>::from_oop(none_type_class_),
            dunder_name(DunderName::Class),
            DescriptorInfo::make(StorageLocation::not_found(),
                                 inline_class_flags,
                                 DescriptorSpecialKind::ShapeClass),
            0, 0, immutable_shape_flags());
        BuiltinClassDefinition not_implemented_type_definition =
            make_not_implemented_type_class(this);
        not_implemented_type_class_ = not_implemented_type_definition.cls;
        register_builtin_class(not_implemented_type_definition);
        not_implemented_shape_ =
            Shape::make_immortal_root_with_single_descriptor(
                this,
                TValue<ClassObject>::from_oop(not_implemented_type_class_),
                dunder_name(DunderName::Class),
                DescriptorInfo::make(StorageLocation::not_found(),
                                     inline_class_flags,
                                     DescriptorSpecialKind::ShapeClass),
                0, 0, immutable_shape_flags());
        BuiltinClassDefinition ellipsis_type_definition =
            make_ellipsis_type_class(this);
        ellipsis_type_class_ = ellipsis_type_definition.cls;
        register_builtin_class(ellipsis_type_definition);
        ellipsis_shape_ = Shape::make_immortal_root_with_single_descriptor(
            this, TValue<ClassObject>::from_oop(ellipsis_type_class_),
            dunder_name(DunderName::Class),
            DescriptorInfo::make(StorageLocation::not_found(),
                                 inline_class_flags,
                                 DescriptorSpecialKind::ShapeClass),
            0, 0, immutable_shape_flags());
        register_builtin_class(make_list_class(this));
        register_builtin_class(make_bytes_class(this));
        register_builtin_class(make_bytearray_class(this));
        register_builtin_class(make_dict_class(this));
        register_builtin_class(make_slotdict_class(this));
        register_builtin_class(make_slice_class(this));
        register_builtin_class(make_float_class(this));
        register_builtin_class(make_module_class(this));
        register_builtin_class(make_module_loader_class(this));
        register_builtin_class(make_module_spec_class(this));
        TValue<String> builtins_name =
            get_or_create_interned_string_value(L"builtins");
        TValue<String> empty_package = get_or_create_interned_string_value(L"");
        global_builtins_module_ = Optional<TValue<ModuleObject>>::some(
            make_immortal_object_value<ModuleObject>(
                get_default_thread(), builtins_name, Value::not_present(),
                Value::None(), empty_package.raw_value(), Value::None(),
                Value::None(), Value::not_present()));
        register_builtin_class(make_cell_class(this));
        register_builtin_class(make_function_class(this));
        register_builtin_class(make_bound_method_class(this));
        register_builtin_class(make_static_method_class(this));
        register_builtin_class(make_class_method_class(this));
        register_builtin_class(make_code_object_class(this));
        register_builtin_class(make_range_iterator_class(this));
        register_builtin_class(make_tuple_iterator_class(this));
        register_builtin_class(make_enumerate_class(this));
        register_builtin_class(make_property_class(this));
        register_builtin_class(make_zip_class(this));
        register_builtin_class(make_string_iterator_class(this));
        register_builtin_class(make_list_iterator_class(this));
        register_builtin_class(make_bytearray_iterator_class(this));
        register_builtin_class(make_bytes_iterator_class(this));
        register_builtin_class(make_dict_keys_view_class(this));
        register_builtin_class(make_dict_values_view_class(this));
        register_builtin_class(make_dict_items_view_class(this));
        register_builtin_class(make_dict_key_iterator_class(this));
        register_builtin_class(make_dict_value_iterator_class(this));
        register_builtin_class(make_dict_item_iterator_class(this));
        BuiltinClassDefinition base_exception_definition =
            make_base_exception_class(this);
        ClassObject *base_exception = base_exception_definition.cls;
        register_builtin_class(base_exception_definition);
        register_builtin_class(make_exception_subclass(
            this, L"KeyboardInterrupt", base_exception));
        register_builtin_class(
            make_exception_subclass(this, L"SystemExit", base_exception));
        BuiltinClassDefinition exception_definition =
            make_exception_class(this, base_exception);
        ClassObject *exception = exception_definition.cls;
        register_builtin_class(exception_definition);
        BuiltinClassDefinition import_error_definition =
            make_exception_subclass(this, L"ImportError", exception);
        ClassObject *import_error = import_error_definition.cls;
        register_builtin_class(import_error_definition);
        register_builtin_class(make_exception_subclass(
            this, L"ModuleNotFoundError", import_error));
        BuiltinClassDefinition name_error_definition =
            make_exception_subclass(this, L"NameError", exception);
        ClassObject *name_error = name_error_definition.cls;
        register_builtin_class(name_error_definition);
        register_builtin_class(
            make_exception_subclass(this, L"UnboundLocalError", name_error));
        BuiltinClassDefinition type_error_definition =
            make_exception_subclass(this, L"TypeError", exception);
        ClassObject *type_error = type_error_definition.cls;
        register_builtin_class(type_error_definition);
        auto value_error_definition =
            make_exception_subclass(this, L"ValueError", exception);
        ClassObject *value_error = value_error_definition.cls;
        register_builtin_class(value_error_definition);
        auto unicode_error_definition =
            make_exception_subclass(this, L"UnicodeError", value_error);
        ClassObject *unicode_error = unicode_error_definition.cls;
        register_builtin_class(unicode_error_definition);
        register_builtin_class(make_exception_subclass(
            this, L"UnicodeEncodeError", unicode_error));
        register_builtin_class(make_exception_subclass(
            this, L"UnicodeDecodeError", unicode_error));
        BuiltinClassDefinition arithmetic_error_definition =
            make_exception_subclass(this, L"ArithmeticError", exception);
        ClassObject *arithmetic_error = arithmetic_error_definition.cls;
        register_builtin_class(arithmetic_error_definition);
        register_builtin_class(make_exception_subclass(
            this, L"FloatingPointError", arithmetic_error));
        register_builtin_class(
            make_exception_subclass(this, L"OverflowError", arithmetic_error));
        register_builtin_class(make_exception_subclass(
            this, L"ZeroDivisionError", arithmetic_error));
        BuiltinClassDefinition syntax_error_definition =
            make_exception_subclass(this, L"SyntaxError", exception);
        ClassObject *syntax_error = syntax_error_definition.cls;
        register_builtin_class(syntax_error_definition);
        BuiltinClassDefinition indentation_error_definition =
            make_exception_subclass(this, L"IndentationError", syntax_error);
        ClassObject *indentation_error = indentation_error_definition.cls;
        register_builtin_class(indentation_error_definition);
        register_builtin_class(
            make_exception_subclass(this, L"TabError", indentation_error));
        register_builtin_class(
            make_exception_subclass(this, L"SystemError", exception));
        BuiltinClassDefinition runtime_error_definition =
            make_exception_subclass(this, L"RuntimeError", exception);
        ClassObject *runtime_error = runtime_error_definition.cls;
        register_builtin_class(runtime_error_definition);
        register_builtin_class(
            make_exception_subclass(this, L"RecursionError", runtime_error));
        register_builtin_class(make_exception_subclass(
            this, L"PythonFinalizationError", runtime_error));
        register_builtin_class(make_exception_subclass(
            this, L"NotImplementedError", runtime_error));
        register_builtin_class(
            make_exception_subclass(this, L"AssertionError", exception));
        register_builtin_class(
            make_exception_subclass(this, L"AttributeError", exception));
        BuiltinClassDefinition lookup_error_definition =
            make_exception_subclass(this, L"LookupError", exception);
        ClassObject *lookup_error = lookup_error_definition.cls;
        register_builtin_class(lookup_error_definition);
        register_builtin_class(
            make_exception_subclass(this, L"IndexError", lookup_error));
        register_builtin_class(
            make_exception_subclass(this, L"KeyError", lookup_error));
        register_builtin_class(make_stop_iteration_class(this, exception));
        auto os_error_definition =
            make_os_error_class(this, L"OSError", exception, true);
        ClassObject *os_error = os_error_definition.cls;
        register_builtin_class(os_error_definition);
        for(const wchar_t *name:
            {L"BlockingIOError", L"ChildProcessError", L"FileExistsError",
             L"FileNotFoundError", L"InterruptedError", L"IsADirectoryError",
             L"NotADirectoryError", L"PermissionError", L"ProcessLookupError",
             L"TimeoutError"})
            register_builtin_class(make_os_error_class(this, name, os_error));
        auto connection_definition =
            make_os_error_class(this, L"ConnectionError", os_error);
        ClassObject *connection = connection_definition.cls;
        register_builtin_class(connection_definition);
        for(const wchar_t *name:
            {L"BrokenPipeError", L"ConnectionAbortedError",
             L"ConnectionRefusedError", L"ConnectionResetError"})
            register_builtin_class(make_os_error_class(this, name, connection));
        register_builtin_class(
            make_exception_subclass(this, L"BufferError", exception));
        register_builtin_class(
            make_exception_subclass(this, L"EOFError", exception));
        register_builtin_class(
            make_exception_subclass(this, L"MemoryError", exception));
        register_builtin_class(
            make_exception_subclass(this, L"ReferenceError", exception));
        BuiltinClassDefinition warning_definition =
            make_exception_subclass(this, L"Warning", exception);
        ClassObject *warning = warning_definition.cls;
        register_builtin_class(warning_definition);
        register_builtin_class(
            make_exception_subclass(this, L"BytesWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"DeprecationWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"EncodingWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"FutureWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"ImportWarning", warning));
        register_builtin_class(make_exception_subclass(
            this, L"PendingDeprecationWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"ResourceWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"RuntimeWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"SyntaxWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"UnicodeWarning", warning));
        register_builtin_class(
            make_exception_subclass(this, L"UserWarning", warning));

        register_builtin_class(make_io_base_class(this));
        register_builtin_class(make_raw_io_base_class(this));
        register_builtin_class(make_buffered_io_base_class(this));
        register_builtin_class(make_file_io_class(this));
        register_builtin_class(make_random_engine_class(this));
        register_builtin_class(make_weak_reference_class(this));
        register_builtin_class(make_unsupported_operation_class(this));

        install_type_class_methods(this);
        install_object_class_methods(this);
        install_exception_class_methods(this);
        install_os_error_methods(this);
        install_str_class_methods(this);
        install_bytes_class_methods(this);
        install_text_codec_methods(this);
        install_bytearray_class_methods(this);
        install_int_class_methods(this);
        install_bool_class_methods(this);
        install_none_type_class_methods(this);
        install_not_implemented_type_class_methods(this);
        install_ellipsis_type_class_methods(this);
        install_list_class_methods(this);
        install_tuple_class_methods(this);
        install_dict_class_methods(this, type_error);
        dict_insert_if_absent_known_hash_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_dict_insert_if_absent_known_hash_function(this),
                "creating keyword helper"));
        call_keyword_error_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_call_keyword_error_function(this),
                "creating keyword helper"));
        call_keyword_merge_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_call_keyword_merge_function(this),
                "creating keyword helper"));
        call_keyword_add_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_call_keyword_add_function(this),
                "creating keyword helper"));
        install_slotdict_class_methods(this);
        install_function_class_methods(this);
        install_static_method_class_methods(this);
        install_class_method_class_methods(this);
        install_slice_class_methods(this);
        install_io_base_methods(this);
        install_file_io_methods(this);
        install_float_class_methods(this);
        install_module_class_methods(this);

        return builtin_classes;
    }

    void VirtualMachine::initialize_module_bootstrap(
        std::span<const std::wstring> argv)
    {
        Borrowed<TValue<ModuleObject>> builtins_module =
            global_builtins_module();

        TValue<String> sys_name = get_or_create_interned_string_value(L"sys");
        TValue<String> builtins_name =
            get_or_create_interned_string_value(L"builtins");
        TValue<String> builtin_kind =
            get_or_create_interned_string_value(L"builtin");
        TValue<String> builtin_origin =
            get_or_create_interned_string_value(L"built-in");
        TValue<String> empty_package = get_or_create_interned_string_value(L"");
        ModuleLoaderObject *builtins_loader =
            make_immortal_object_raw<ModuleLoaderObject>(
                builtin_kind.raw_value(), Value::None(), Value::None());
        ModuleSpecObject *builtins_spec =
            make_immortal_object_raw<ModuleSpecObject>(
                builtins_name.raw_value(), Value::from_oop(builtins_loader),
                builtin_origin.raw_value(), Value::None(), Value::False(),
                empty_package.raw_value());
        bool installed_builtins_loader = unwrap_bootstrap_expected(
            this,
            builtins_module.extract()->set_own_property(
                get_default_thread(),
                get_or_create_interned_string_value(L"__loader__"),
                Value::from_oop(builtins_loader)),
            "installing module binding");
        bool installed_builtins_spec = unwrap_bootstrap_expected(
            this,
            builtins_module.extract()->set_own_property(
                get_default_thread(),
                get_or_create_interned_string_value(L"__spec__"),
                Value::from_oop(builtins_spec)),
            "installing module binding");
        assert(installed_builtins_loader);
        assert(installed_builtins_spec);
        (void)installed_builtins_loader;
        (void)installed_builtins_spec;

        ModuleLoaderObject *sys_loader =
            make_immortal_object_raw<ModuleLoaderObject>(
                builtin_kind.raw_value(), Value::None(), Value::None());
        ModuleSpecObject *sys_spec = make_immortal_object_raw<ModuleSpecObject>(
            sys_name.raw_value(), Value::from_oop(sys_loader),
            builtin_origin.raw_value(), Value::None(), Value::False(),
            empty_package.raw_value());
        sys_module_ = Optional<TValue<ModuleObject>>::some(
            make_immortal_object_value<ModuleObject>(
                get_default_thread(), sys_name, builtins_module.raw_value(),
                Value::None(), empty_package.raw_value(),
                Value::from_oop(sys_loader), Value::from_oop(sys_spec),
                Value::not_present()));

        imported_modules_ = Optional<TValue<Dict>>::some(
            make_immortal_object_value<Dict>(get_default_thread()));

        TValue<String> current_directory =
            get_or_create_interned_string_value(L"");
        TValue<String> build_stdlib_dir =
            get_or_create_interned_string_value(CL_BUILD_STDLIB_DIR);
        TValue<String> stdlib_dir =
            get_or_create_interned_string_value(CL_STDLIB_DIR);
        List *path = make_immortal_object_raw<List>(get_default_thread(), 3);
        path->set_item_unchecked(get_default_thread(), 0,
                                 current_directory.raw_value());
        path->set_item_unchecked(get_default_thread(), 1,
                                 build_stdlib_dir.raw_value());
        path->set_item_unchecked(get_default_thread(), 2,
                                 stdlib_dir.raw_value());

        TValue<String> modules_name =
            get_or_create_interned_string_value(L"modules");
        TValue<String> path_name = get_or_create_interned_string_value(L"path");
        bool installed_modules =
            unwrap_bootstrap_expected(this,
                                      sys_module().extract()->set_own_property(
                                          get_default_thread(), modules_name,
                                          imported_modules().raw_value()),
                                      "installing module binding");
        bool installed_path = unwrap_bootstrap_expected(
            this,
            sys_module().extract()->set_own_property(
                get_default_thread(), path_name, Value::from_oop(path)),
            "installing module binding");
        assert(installed_modules);
        assert(installed_path);
        (void)installed_modules;
        (void)installed_path;

        install_sys_static_attributes(this, sys_module().extract(), argv);

        unwrap_bootstrap_expected(
            this,
            imported_modules().extract()->set_item_for_str(
                get_default_thread(), sys_name, sys_module().raw_value()),
            "installing sys module");
        unwrap_bootstrap_expected(
            this,
            imported_modules().extract()->set_item_for_str(
                get_default_thread(),
                get_or_create_interned_string_value(L"builtins"),
                builtins_module.raw_value()),
            "installing builtins module");
    }

    void VirtualMachine::initialize_builtins(std::span<const std::wstring> argv)
    {
        std::vector<BuiltinClassDefinition> builtin_classes =
            initialize_builtin_types();
        get_default_thread()->refresh_class_for_native_layout_cache();

        initialize_module_bootstrap(argv);

        Borrowed<TValue<ModuleObject>> builtins_module =
            global_builtins_module();
        // This module is VM-owned but deliberately absent from import
        // discovery.
        builtin_implementation_module_ = Optional<TValue<ModuleObject>>::some(
            make_immortal_object_value<ModuleObject>(
                get_default_thread(),
                get_or_create_interned_string_value(L"_clover_builtin_impl"),
                make_object_value<Dict>(get_default_thread()).raw_value(),
                Value::None(),
                get_or_create_interned_string_value(L"").raw_value(),
                Value::None(), Value::None(), Value::not_present()));
        Borrowed<TValue<ModuleObject>> implementation =
            builtin_implementation_module();
        ModuleObject *implementation_module = implementation.extract();
        auto install_implementation_binding = [&](TValue<String> name,
                                                  Value value) {
            bool installed = unwrap_bootstrap_expected(
                this,
                implementation_module->set_own_property(get_default_thread(),
                                                        name, value),
                "installing module binding");
            assert(installed);
            (void)installed;
        };

        auto install_builtin_binding = [&](TValue<String> name, Value value) {
            bool installed = unwrap_bootstrap_expected(
                this,
                builtins_module.extract()->set_own_property(
                    get_default_thread(), name, value),
                "installing module binding");
            assert(installed);
            (void)installed;
        };

        for(const BuiltinClassDefinition &definition: builtin_classes)
        {
            if(definition.builtins_visibility != BuiltinsVisibility::Public)
            {
                continue;
            }
            install_builtin_binding(definition.cls->get_name(),
                                    Value::from_oop(definition.cls));
        }

        install_builtin_binding(
            get_or_create_interned_string_value(L"__clover_method_type__"),
            Value::from_oop(
                class_for_native_layout(NativeLayoutId::BoundMethod)));

        install_builtin_binding(get_or_create_interned_string_value(L"True"),
                                Value::True());
        install_builtin_binding(get_or_create_interned_string_value(L"False"),
                                Value::False());
        install_builtin_binding(get_or_create_interned_string_value(L"None"),
                                Value::None());
        install_builtin_binding(
            get_or_create_interned_string_value(L"NotImplemented"),
            Value::NotImplemented());
        install_builtin_binding(
            get_or_create_interned_string_value(L"Ellipsis"),
            Value::Ellipsis());

        TValue<Tuple> range_defaults = make_object_value<Tuple>(2);
        range_defaults.extract()->initialize_item_unchecked(
            get_default_thread(), 0, Value::None());
        range_defaults.extract()->initialize_item_unchecked(
            get_default_thread(), 1, Value::None());
        const auto builtin_metadata =
            NativeFunctionMetadata::for_builtin_module(
                *builtins_module.extract());
        const auto range_method = with_defaults(
            builtin_intrinsic_method(L"range", builtin_range), range_defaults);
        ThreadState *thread = get_default_thread();
        range_builtin =
            unwrap_bootstrap_expected(
                this,
                make_intrinsic_function(this, range_method, builtin_metadata),
                "installing range")
                .raw_value();
        install_builtin_binding(
            get_or_create_interned_string_value(range_method.name),
            range_builtin);
        for(const wchar_t *alias: {L"IOError", L"EnvironmentError"})
            install_builtin_binding(get_or_create_interned_string_value(alias),
                                    Value::from_oop(class_for_native_layout(
                                        NativeLayoutId::OSError)));
        unwrap_bootstrap_expected(
            this,
            install_builtin_function_bindings(this, implementation_module),
            "installing builtin functions");

        TValue<Tuple> import_defaults = make_object_value<Tuple>(4);
        import_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                             Value::None());
        import_defaults.extract()->initialize_item_unchecked(thread, 1,
                                                             Value::None());
        import_defaults.extract()->initialize_item_unchecked(
            thread, 2, make_object_value<Tuple>(0).raw_value());
        import_defaults.extract()->initialize_item_unchecked(
            thread, 3, Value::from_smi(0));
        const auto import_method = with_defaults(
            builtin_intrinsic_method(L"__import__", builtin_import),
            import_defaults);
        install_builtin_binding(
            get_or_create_interned_string_value(import_method.name),
            unwrap_bootstrap_expected(
                this,
                make_intrinsic_function(this, import_method, builtin_metadata),
                "installing __import__")
                .raw_value());

        hash_value_helper_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_hash_value_helper_function(this),
                "creating hash value helper"));
        test_equal_helper_function_ =
            Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                this, make_test_equal_helper_function(this),
                "creating test equal helper"));
        os_error_errno_map_ = Optional<TValue<Dict>>::some(
            unwrap_bootstrap_expected(this, make_os_error_errno_map(thread),
                                      "building OSError errno map"));

        const OrderingOp ordering_operations[] = {
            OrderingOp::Less, OrderingOp::LessEqual, OrderingOp::Greater,
            OrderingOp::GreaterEqual};
        for(size_t i = 0; i < std::size(ordering_operations); ++i)
        {
            ordering_helper_functions_[i] =
                Optional<TValue<Function>>::some(unwrap_bootstrap_expected(
                    this,
                    make_ordering_helper_function(this, ordering_operations[i]),
                    "creating ordering helper"));
        }

        // Retain the native allocator without creating a class lookup cache:
        // installing Python dict methods later replaces the __new__ slot.
        install_implementation_binding(
            get_or_create_interned_string_value(L"_clover_dict_allocate"),
            dict_class()->get_own_property(dunder_name(DunderName::New)));

        install_implementation_binding(
            get_or_create_interned_string_value(
                L"_clover_raise_duplicate_keyword"),
            call_keyword_error_function().raw_value());
        install_implementation_binding(
            get_or_create_interned_string_value(
                L"_clover_raise_call_mapping_error"),
            unwrap_bootstrap_expected(
                this,
                make_intrinsic_function(this, raise_call_keyword_mapping_error),
                "creating mapping error helper")
                .raw_value());

        install_implementation_binding(
            get_or_create_interned_string_value(L"_clover_io_unsupported"),
            Value::from_oop(
                thread->class_for_builtin_name(L"UnsupportedOperation")));
        for(auto entry:
            {std::pair{L"IOBase", NativeLayoutId::IOBase},
             std::pair{L"BufferedIOBase", NativeLayoutId::BufferedIOBase}})
            install_implementation_binding(
                get_or_create_interned_string_value(entry.first),
                Value::from_oop(thread->class_for_native_layout(entry.second)));
        install_implementation_binding(
            get_or_create_interned_string_value(L"_clover_weakref_type"),
            Value::from_oop(thread->class_for_native_layout(
                NativeLayoutId::WeakReference)));
        install_io_base_helpers(this, implementation_module);
        install_unicode_error_helpers(this, implementation_module);
        install_bytearray_helpers(this, implementation_module);
        install_bytes_helpers(this, implementation_module);
        install_float_helpers(this, implementation_module);
        install_int_helpers(this, implementation_module);
        install_str_helpers(this, implementation_module);
        install_enumerate_helpers(this, implementation_module);
        install_property_helpers(this, implementation_module);
        install_zip_helpers(this, implementation_module);

        // Seed dependencies explicitly: empty __builtins__ disables public
        // fallback.
        const wchar_t *seed_names[] = {L"list",
                                       L"tuple",
                                       L"slice",
                                       L"bytearray",
                                       L"bytes",
                                       L"dict",
                                       L"float",
                                       L"int",
                                       L"str",
                                       L"object",
                                       L"isinstance",
                                       L"__clover_method_type__",
                                       L"staticmethod",
                                       L"TypeError",
                                       L"ValueError",
                                       L"UnicodeEncodeError",
                                       L"UnicodeDecodeError",
                                       L"IndexError",
                                       L"StopIteration",
                                       L"NotImplemented",
                                       L"True",
                                       L"False",
                                       L"None",
                                       L"Ellipsis",
                                       L"AttributeError",
                                       L"RuntimeError",
                                       L"BlockingIOError",
                                       L"BaseException",
                                       L"OSError"};
        for(const wchar_t *name: seed_names)
        {
            TValue<String> key = get_or_create_interned_string_value(name);
            Value value = builtins_module.extract()->get_own_property(key);
            assert(!value.is_not_present());
            install_implementation_binding(key, value);
        }
        install_implementation_binding(
            get_or_create_interned_string_value(L"sys"),
            sys_module().raw_value());

        Expected<CodeObject *> builtins_code = thread->compile_in_module(
            trusted_builtin_source, StartRule::File, implementation_module,
            LanguageMode::TrustedCloverExtensions);
        if(builtins_code.has_exception())
        {
            fatal_bootstrap_python_exception(
                thread, "compiling trusted builtin_implementations.py");
        }
        Value result = thread->run_clovervm_code_object(builtins_code.value());
        if(result.is_exception_marker())
        {
            fatal_bootstrap_python_exception(
                thread, "initializing trusted builtin_implementations.py");
        }

        implementation_module = implementation.extract();
        Value enumerate_call = implementation_module->get_own_property(
            get_or_create_interned_string_value(L"_clover_enumerate_call"));
        if(!has_native_layout<Function>(enumerate_call))
        {
            fatal(
                "trusted builtin source did not define enumerate constructor");
        }
        enumerate_call_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(enumerate_call));

        Value to_exact_tuple = implementation_module->get_own_property(
            get_or_create_interned_string_value(
                L"_clover_iterable_to_exact_tuple"));
        if(!has_native_layout<Function>(to_exact_tuple))
        {
            fatal("trusted builtin_implementations.py did not define "
                  "exact-tuple helper");
        }
        iterable_to_exact_tuple_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(to_exact_tuple));

        Value to_exact_list = implementation_module->get_own_property(
            get_or_create_interned_string_value(
                L"_clover_iterable_to_exact_list"));
        if(!has_native_layout<Function>(to_exact_list))
        {
            fatal("trusted builtin_implementations.py did not define "
                  "exact-list helper");
        }
        iterable_to_exact_list_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(to_exact_list));

        Value keyword_mapping = implementation_module->get_own_property(
            get_or_create_interned_string_value(
                L"_clover_merge_call_keyword_mapping"));
        if(!has_native_layout<Function>(keyword_mapping))
        {
            fatal("trusted builtin_implementations.py did not define keyword "
                  "mapping helper");
        }
        call_keyword_mapping_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(keyword_mapping));

        Value list_extend = implementation_module->get_own_property(
            get_or_create_interned_string_value(L"_clover_list_extend"));
        if(!has_native_layout<Function>(list_extend))
        {
            fatal("trusted builtin_implementations.py did not define "
                  "list-extend helper");
        }
        list_extend_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(list_extend));

        const wchar_t *export_names[] = {
            L"abs",     L"iter",    L"next",    L"repr", L"hash",
            L"len",     L"getattr", L"hasattr", L"vars", L"dir",
            L"globals", L"locals",  L"print",   L"pow",  L"sum",
            L"any",     L"all",     L"min",     L"max",  L"sorted"};
        for(const wchar_t *name: export_names)
        {
            TValue<String> key = get_or_create_interned_string_value(name);
            Value function = implementation_module->get_own_property(key);
            if(!has_native_layout<Function>(function))
            {
                fatal("trusted builtin_implementations.py did not define "
                      "public builtin");
            }
            install_builtin_binding(key, function);
        }
        Value bytearray_snapshot = implementation_module->get_own_property(
            get_or_create_interned_string_value(L"_clover_bytearray_snapshot"));
        if(!has_native_layout<Function>(bytearray_snapshot))
            fatal("trusted builtin source did not define bytearray snapshot "
                  "helper");
        bytearray_snapshot_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(bytearray_snapshot));
        install_io_base_python_methods(this, implementation_module);
        install_unicode_error_methods(this, implementation_module);
        install_bytearray_python_methods(this, implementation_module);
        install_bytes_python_methods(this, implementation_module);
        install_float_python_methods(this, implementation_module);
        install_int_python_methods(this, implementation_module);
        install_str_python_methods(this, implementation_module);
        install_dict_python_methods(this, implementation_module);
        install_list_python_methods(this, implementation_module);
        install_tuple_python_methods(this, implementation_module);
        install_enumerate_python_methods(this, implementation_module);
        install_bound_method_class_methods(this, implementation_module);
        install_weak_reference_methods(this, implementation_module);
        install_static_method_python_methods(this, implementation_module);
        install_property_python_methods(this, implementation_module);
        install_zip_python_methods(this, implementation_module);
        install_slice_python_methods(this, implementation_module);

        TValue<String> membership_iter_fallback_name =
            get_or_create_interned_string_value(
                L"_clover_iter_membership_fallback");
        Value membership_iter_fallback_value =
            implementation_module->get_own_property(
                membership_iter_fallback_name);
        if(!has_native_layout<Function>(membership_iter_fallback_value))
        {
            fatal("trusted builtin_implementations.py did not define iter "
                  "membership "
                  "fallback");
        }
        membership_iter_fallback_function_ = Optional<TValue<Function>>::some(
            TValue<Function>::from_value_assumed(
                membership_iter_fallback_value));

        Value acquired_iterator_membership =
            implementation_module->get_own_property(
                get_or_create_interned_string_value(
                    L"_clover_acquired_iterator_membership"));
        if(!has_native_layout<Function>(acquired_iterator_membership))
        {
            fatal("trusted builtin_implementations.py did not define acquired "
                  "iterator membership");
        }
        membership_acquired_iterator_function_ =
            Optional<TValue<Function>>::some(
                TValue<Function>::from_value_assumed(
                    acquired_iterator_membership));

        TValue<String> membership_sequence_fallback_name =
            get_or_create_interned_string_value(
                L"_clover_sequence_membership_fallback");
        Value membership_sequence_fallback_value =
            implementation_module->get_own_property(
                membership_sequence_fallback_name);
        if(!has_native_layout<Function>(membership_sequence_fallback_value))
        {
            fatal("trusted builtin_implementations.py did not define sequence "
                  "membership "
                  "fallback");
        }
        membership_sequence_fallback_function_ =
            Optional<TValue<Function>>::some(
                TValue<Function>::from_value_assumed(
                    membership_sequence_fallback_value));

        Expected<CodeObject *> sys_code = thread->compile_in_module(
            trusted_sys_source, StartRule::File, sys_module().extract(),
            LanguageMode::TrustedCloverExtensions);
        if(sys_code.has_exception())
        {
            fatal_bootstrap_python_exception(thread,
                                             "compiling trusted sys.py");
        }
        result = thread->run_clovervm_code_object(sys_code.value());
        if(result.is_exception_marker())
        {
            fatal_bootstrap_python_exception(thread,
                                             "initializing trusted sys.py");
        }

        for(const BuiltinClassDefinition &definition: builtin_classes)
        {
            definition.cls->freeze(thread);
        }

        // Preload the bundled implementation so startup imports cannot
        // resolve io or _textio from the working directory.
        result = load_bootstrap_textio(thread, trusted_textio_source);
        if(result.is_exception_marker())
            fatal_bootstrap_python_exception(thread, "loading trusted _textio");
        if(!has_native_layout<ModuleObject>(result))
            fatal("trusted _textio did not produce a module");
        StackRoot<TValue<ModuleObject>> textio_module(
            thread, TValue<ModuleObject>::from_value_assumed(result));
        TValue<String> open_name = get_or_create_interned_string_value(L"open");
        Value open = textio_module.extract()->get_own_property(open_name);
        if(!has_native_layout<Function>(open))
            fatal("trusted _textio did not define open");
        if(!unwrap_bootstrap_expected(
               this,
               global_builtins_module().extract()->set_own_property(
                   thread, open_name, open),
               "installing builtins.open"))
            fatal("could not install builtins.open");
        Value wrapper = textio_module.extract()->get_own_property(
            get_or_create_interned_string_value(L"TextIOWrapper"));
        Value install_streams = implementation.extract()->get_own_property(
            get_or_create_interned_string_value(
                L"_clover_install_standard_streams"));
        if(!has_native_layout<ClassObject>(wrapper) ||
           !has_native_layout<Function>(install_streams))
            fatal("trusted bootstrap did not define standard stream setup");
        result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(install_streams), wrapper,
            Value::from_oop(class_for_native_layout(NativeLayoutId::FileIO)),
            Value::from_smi(EBADF), Value::from_smi(EISDIR));
        if(result.is_exception_marker())
            fatal_bootstrap_python_exception(thread,
                                             "installing standard streams");
    }

    bool
    VirtualMachine::requires_interpreted_caller(TValue<Function> function) const
    {
        // Both wrappers read the immediate caller's interpreter frame.
        // Use their private bindings even if public builtins are rebound.
        ModuleObject *module = builtin_implementation_module().extract();
        CodeObject *code = function.extract()->code_object.extract();
        if(code->get_defining_module().extract() != module)
            return false;

        auto matches = [&](const wchar_t *name) {
            String *key = interned_strings.find_raw(name);
            return module->get_own_property(TValue<String>::from_oop(key)) ==
                   function.raw_value();
        };
        return matches(L"globals") || matches(L"locals");
    }

    TValue<ClassObject> VirtualMachine::buffered_reader_class() const
    {
        String *name = interned_strings.find_raw(L"BufferedReader");
        if(name == nullptr)
        {
            fatal("BufferedReader name missing after builtin bootstrap");
        }
        return TValue<ClassObject>::from_value_assumed(
            builtin_implementation_module().extract()->get_own_property(
                TValue<String>::from_oop(name)));
    }

    TValue<ClassObject> VirtualMachine::buffered_writer_class() const
    {
        String *name = interned_strings.find_raw(L"BufferedWriter");
        if(name == nullptr)
        {
            fatal("BufferedWriter name missing after builtin bootstrap");
        }
        return TValue<ClassObject>::from_value_assumed(
            builtin_implementation_module().extract()->get_own_property(
                TValue<String>::from_oop(name)));
    }

    TValue<Function> VirtualMachine::enumerate_call_function() const
    {
        assert(enumerate_call_function_.has_value());
        return enumerate_call_function_.value();
    }

    TValue<Function> VirtualMachine::iterable_to_exact_tuple_function() const
    {
        assert(iterable_to_exact_tuple_function_.has_value());
        return iterable_to_exact_tuple_function_.value();
    }

    TValue<Function> VirtualMachine::bytearray_snapshot_function() const
    {
        assert(bytearray_snapshot_function_.has_value());
        return bytearray_snapshot_function_.value();
    }

    TValue<Function> VirtualMachine::iterable_to_exact_list_function() const
    {
        assert(iterable_to_exact_list_function_.has_value());
        return iterable_to_exact_list_function_.value();
    }

    TValue<Function>
    VirtualMachine::dict_insert_if_absent_known_hash_function() const
    {
        assert(dict_insert_if_absent_known_hash_function_.has_value());
        return dict_insert_if_absent_known_hash_function_.value();
    }

    TValue<Function> VirtualMachine::call_keyword_error_function() const
    {
        assert(call_keyword_error_function_.has_value());
        return call_keyword_error_function_.value();
    }

    TValue<Function> VirtualMachine::call_keyword_mapping_function() const
    {
        assert(call_keyword_mapping_function_.has_value());
        return call_keyword_mapping_function_.value();
    }

    TValue<Function> VirtualMachine::call_keyword_merge_function() const
    {
        assert(call_keyword_merge_function_.has_value());
        return call_keyword_merge_function_.value();
    }

    TValue<Function> VirtualMachine::call_keyword_add_function() const
    {
        assert(call_keyword_add_function_.has_value());
        return call_keyword_add_function_.value();
    }

    TValue<Function> VirtualMachine::list_extend_function() const
    {
        assert(list_extend_function_.has_value());
        return list_extend_function_.value();
    }

    TValue<Function> VirtualMachine::membership_iter_fallback_function() const
    {
        assert(membership_iter_fallback_function_.has_value());
        return membership_iter_fallback_function_.value();
    }

    TValue<Function>
    VirtualMachine::membership_acquired_iterator_function() const
    {
        assert(membership_acquired_iterator_function_.has_value());
        return membership_acquired_iterator_function_.value();
    }

    TValue<Function> VirtualMachine::hash_value_helper_function() const
    {
        assert(hash_value_helper_function_.has_value());
        return hash_value_helper_function_.value();
    }

    TValue<Function> VirtualMachine::test_equal_helper_function() const
    {
        assert(test_equal_helper_function_.has_value());
        return test_equal_helper_function_.value();
    }

    TValue<Function>
    VirtualMachine::ordering_helper_function(OrderingOp operation) const
    {
        size_t index;
        switch(operation)
        {
            case OrderingOp::Less:
                index = 0;
                break;
            case OrderingOp::LessEqual:
                index = 1;
                break;
            case OrderingOp::Greater:
                index = 2;
                break;
            case OrderingOp::GreaterEqual:
                index = 3;
                break;
            default:
                fatal("invalid ordering helper operation");
        }
        assert(ordering_helper_functions_[index].has_value());
        return ordering_helper_functions_[index].value();
    }

    TValue<Function>
    VirtualMachine::membership_sequence_fallback_function() const
    {
        assert(membership_sequence_fallback_function_.has_value());
        return membership_sequence_fallback_function_.value();
    }

}  // namespace cl
