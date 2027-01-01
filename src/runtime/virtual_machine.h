#ifndef CL_VIRTUAL_MACHINE_H
#define CL_VIRTUAL_MACHINE_H

#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <absl/container/flat_hash_map.h>

#include "api/clover_entry.h"
#include "build_config.h"
#include "builtin_types/intern_store.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "gc/collection_policy.h"
#include "jit/code_cache_types.h"
#include "memory/bump_heap.h"
#include "memory/heap_construction.h"
#include "memory/heap_reference_slot.h"
#include "memory/root.h"
#include "memory/safepoint_requests.h"
#include "memory/slab_pool.h"
#include "object_model/class_object.h"
#include "object_model/heap_ptr.h"
#include "object_model/member.h"
#include "object_model/shape_key.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "object_model/value_tags.h"
#include "runtime/direct_mapped_pc_cache.h"
#include "runtime/operator_dispatch.h"
#include "runtime/ordering_op.h"
#include "runtime/reference_map_table.h"
#include "runtime/thread_state.h"
#include "runtime/trusted_handler.h"
#include "util/result.h"

namespace cl
{
    namespace jit
    {
        class CodeCache;
        class JitCodeObject;
        class AArch64Stubs;
    }  // namespace jit
    namespace gc
    {
        class CloverHeapAdapter;
        class RememberedSet;
    }  // namespace gc

    class CodeObject;
    class Dict;
    class Function;
    class List;
    struct NativeLibraryHandleCache;
    struct PublishedFrameState;

    // Both pointers are borrowed. Only JIT maps have an owner to trace.
    struct ReferenceMapLookup
    {
        const uint32_t *map = nullptr;
        const jit::JitCodeObject *owner = nullptr;

        bool operator==(const ReferenceMapLookup &) const = default;
    };

    using SafepointCallbackForTesting =
        void (*)(void *context, ThreadState *thread, Value accumulator,
                 Value *fp, CodeObject *code_object, uint32_t pc_offset,
                 const PublishedFrameState &scan_record);
    using SafepointTraceObserverForTesting =
        void (*)(void *context, const gc::CloverHeapAdapter &marks);

    enum class DunderName : uint8_t
    {
        Get,
        Set,
        Delete,
        SetName,
        New,
        Init,
        Call,
        Str,
        Repr,
        Bytes,
        Iter,
        Next,
        Class,
        Context,
        Count
    };

    class VirtualMachine
    {
    public:
        explicit VirtualMachine(std::span<const std::wstring> argv = {});
        ~VirtualMachine();
        void flush_standard_streams_for_shutdown();
        void flush_current_output_streams();

        ThreadState *get_default_thread() { return threads[0].get(); }

        // The slab is borrowed from its owning code cache.
        jit::CodeCacheSlab *lookup_code_cache_slab(MachineAddress pc) const
        {
            return code_cache_slabs_.lookup(pc);
        }

        // Borrowed until the JIT code object is reclaimed.
        const jit::JitCodeObject *
        lookup_jit_code_object(MachineAddress pc) const;

        // A miss returns two null pointers, even inside compiled code.
        ReferenceMapLookup lookup_reference_map(MachineAddress pc) const
        {
            return reference_map_cache_.lookup(pc, [this](MachineAddress key) {
                return lookup_reference_map_uncached(key);
            });
        }

        ReferenceMapLookup
        lookup_reference_map_uncached(MachineAddress pc) const;

        // Require exclusive VM access outside stack walks.
        void publish_reference_maps(const ReferenceMapTable &table,
                                    const jit::JitCodeObject *owner);
        void unpublish_reference_maps(const ReferenceMapTable &table,
                                      const jit::JitCodeObject *owner);

        ThreadState *make_new_thread();
        [[nodiscard]] Result<const jit::AArch64Stubs *, jit::JitCodeError>
        aarch64_stubs(ThreadState &thread);
        // Retire the most recent child after its roots and activation unwind.
        // Its stable heap remains part of the VM's sweep inventory.
        void pop_thread_for_testing();

        // Fixed managed-reference fields only; native containers and thread
        // roots are enumerated separately. The callable receives writable
        // slots synchronously.
        template <typename Visitor>
        void visit_persistent_root_slots(Visitor &&visitor);

        template <TrustedHandlerFunction Target>
        void register_trusted_handler(Target target,
                                      TrustedHandlerEffects effects,
                                      TrustedHandlerSemantics semantics =
                                          TrustedHandlerSemantics::Generic)
        {
            assert(target != nullptr);
            register_trusted_handler_metadata(
                erase_trusted_handler_target(target),
                {trusted_handler_arity(target), effects, semantics});
        }

        std::optional<TrustedHandlerMetadata>
        trusted_handler_metadata(TrustedHandlerTarget target) const;

        SafepointRequests &safepoint_requests() { return *safepoint_requests_; }
        void request_collection(CollectionKind kind);
        void clear_safepoint_request() { safepoint_requests_->clear(); }
        void start_forcing_safepoints(SafepointAction action)
        {
            forced_safepoint_action_ = action;
            safepoint_requests_->request(action);
        }
        void stop_forcing_safepoints() { forced_safepoint_action_.reset(); }
        std::optional<SafepointAction> forced_safepoint_action() const
        {
            return forced_safepoint_action_;
        }
        void
        set_safepoint_callback_for_testing(SafepointCallbackForTesting callback,
                                           void *context)
        {
            safepoint_callback_for_testing_ = callback;
            safepoint_callback_context_for_testing_ = context;
        }

        const gc::CollectionStatistics &collection_statistics() const
        {
            return collection_policy_.statistics();
        }

        void set_allocation_budget_for_testing(size_t bytes)
        {
            collection_policy_.set_allocation_budget_for_testing(bytes);
        }

        // The observer borrows the marks until it returns. It must not mutate
        // the managed heap, allocate managed objects, or reenter the VM.
        void set_safepoint_trace_observer_for_testing(
            SafepointTraceObserverForTesting observer, void *context)
        {
            safepoint_trace_observer_for_testing_ = observer;
            safepoint_trace_context_for_testing_ = context;
        }

        SlabPool &get_slab_pool() { return slab_pool; }
        BumpHeap &old_heap_for_testing() { return old_heap; }
        template <typename Visitor> void visit_remembered_sets(Visitor &&visit)
        {
            for(const auto &set: remembered_sets_)
            {
                visit(*set);
            }
        }
        WeakValidityCellArrayBacking *empty_validity_cell_array_backing() const
        {
            return empty_validity_cell_array_backing_;
        }

        size_t immortal_bytes_reserved_for_testing();

        template <typename Source>
        TValue<String> get_or_create_interned_string_value(const Source &str)
        {
            return TValue<String>::from_oop(
                get_or_create_interned_string_raw(str));
        }

        template <typename Source>
        String *get_or_create_interned_string_raw(const Source &str)
        {
            return interned_strings.get_or_create_raw_with_factory(
                str, [this](const Source &value) {
                    if(str_class_ != nullptr)
                    {
                        assert(str_instance_root_shape_ != nullptr);
                        return make_immortal_internal_raw<String>(str_class_,
                                                                  value);
                    }
                    return make_immortal_internal_raw<String>(value);
                });
        }

        Value get_range_builtin() const { return range_builtin; }
        [[nodiscard]] Borrowed<TValue<Dict>> os_error_errno_map() const
        {
            return os_error_errno_map_.borrow().unwrap();
        }
        bool requires_interpreted_caller(TValue<Function> function) const;
        TValue<Function> hash_value_helper_function() const;
        TValue<Function> test_equal_helper_function() const;
        TValue<Function> ordering_helper_function(OrderingOp operation) const;
        TValue<Function> enumerate_call_function() const;
        TValue<Function> iterable_to_exact_tuple_function() const;
        TValue<Function> iterable_to_exact_list_function() const;
        TValue<Function> bytearray_snapshot_function() const;
        TValue<Function> dict_insert_if_absent_known_hash_function() const;
        TValue<Function> call_keyword_error_function() const;
        TValue<Function> call_keyword_merge_function() const;
        TValue<Function> call_keyword_mapping_function() const;
        TValue<Function> call_keyword_add_function() const;
        TValue<Function> list_extend_function() const;
        TValue<Function> membership_iter_fallback_function() const;
        TValue<Function> membership_acquired_iterator_function() const;
        TValue<Function> membership_sequence_fallback_function() const;
        Borrowed<TValue<ModuleObject>> global_builtins_module() const
        {
            return global_builtins_module_.borrow().unwrap();
        }
        Borrowed<TValue<ModuleObject>> sys_module() const;
        TValue<ClassObject> buffered_reader_class() const;
        TValue<ClassObject> buffered_writer_class() const;
        Borrowed<TValue<Dict>> imported_modules() const;
        NativeLibraryHandleCache &native_library_handle_cache();
        void set_global_builtins_module(ModuleObject *module)
        {
            assert(module != nullptr);
            global_builtins_module_ = Optional<TValue<ModuleObject>>::some(
                TValue<ModuleObject>::from_oop(module));
        }

        // Canonical builtin identities, independent of public module bindings.
        ClassObject *builtin_class_by_name(TValue<String> interned_name) const
        {
            auto found = builtin_classes_by_name_.find(interned_name.extract());
            assert(found != builtin_classes_by_name_.end());
            return found->second;
        }

        // Read-only roots for full tracing. Names/classes are immortal and
        // non-moving; the tracer follows outgoing references from each class.
        // No map mutation, managed allocation, or reentry during the visit.
        template <typename Visitor>
        void for_each_builtin_class(Visitor &&visitor) const
        {
            for(const auto &entry: builtin_classes_by_name_)
                visitor(entry.second);
        }

        ClassObject *class_for_native_layout(NativeLayoutId id) const
        {
            return class_for_native_layouts[static_cast<size_t>(id)];
        }
        ClassObject *type_class() const { return type_class_; }
        ClassObject *str_class() const
        {
            return class_for_native_layout(NativeLayoutId::String);
        }
        ClassObject *bytearray_class() const
        {
            return class_for_native_layout(NativeLayoutId::ByteArray);
        }
        ClassObject *bytes_class() const
        {
            return class_for_native_layout(NativeLayoutId::Bytes);
        }
        Shape *str_instance_root_shape() const
        {
            return str_instance_root_shape_;
        }
        ClassObject *list_class() const
        {
            return class_for_native_layout(NativeLayoutId::List);
        }
        ClassObject *list_iterator_class() const
        {
            return class_for_native_layout(NativeLayoutId::ListIterator);
        }
        ClassObject *tuple_class() const
        {
            return class_for_native_layout(NativeLayoutId::Tuple);
        }
        ClassObject *dict_class() const
        {
            return class_for_native_layout(NativeLayoutId::Dict);
        }
        Shape *exact_dict_string_key_shape() const
        {
            return exact_dict_string_key_shape_;
        }
        Shape *exact_dict_general_shape() const
        {
            return exact_dict_general_shape_;
        }
        ClassObject *slotdict_class() const
        {
            return class_for_native_layout(NativeLayoutId::SlotDict);
        }
        ClassObject *slice_class() const
        {
            return class_for_native_layout(NativeLayoutId::Slice);
        }
        Shape *slice_step_none_shape() const { return slice_step_none_shape_; }
        Shape *slice_general_shape() const { return slice_general_shape_; }
        ClassObject *float_class() const
        {
            return class_for_native_layout(NativeLayoutId::Float);
        }
        ClassObject *function_class() const
        {
            return class_for_native_layout(NativeLayoutId::Function);
        }
        ClassObject *module_class() const
        {
            return class_for_native_layout(NativeLayoutId::ModuleObject);
        }
        ClassObject *module_loader_class() const
        {
            return class_for_native_layout(NativeLayoutId::ModuleLoaderObject);
        }
        ClassObject *module_spec_class() const
        {
            return class_for_native_layout(NativeLayoutId::ModuleSpecObject);
        }
        ClassObject *code_class() const
        {
            return class_for_native_layout(NativeLayoutId::CodeObject);
        }
        ClassObject *enumerate_class() const
        {
            return class_for_native_layout(NativeLayoutId::EnumerateIterator);
        }
        ClassObject *zip_class() const
        {
            return class_for_native_layout(NativeLayoutId::ZipIterator);
        }
        ClassObject *range_iterator_class() const
        {
            return class_for_native_layout(NativeLayoutId::RangeIterator);
        }
        ClassObject *tuple_iterator_class() const
        {
            return class_for_native_layout(NativeLayoutId::TupleIterator);
        }
        ClassObject *object_class() const
        {
            return class_for_native_layout(NativeLayoutId::Instance);
        }
        ClassObject *int_class() const { return int_class_; }
        ClassObject *bool_class() const { return bool_class_; }
        ClassObject *none_type_class() const { return none_type_class_; }
        ClassObject *not_implemented_type_class() const
        {
            return not_implemented_type_class_;
        }
        ClassObject *ellipsis_type_class() const
        {
            return ellipsis_type_class_;
        }
        Shape *smi_shape() const { return smi_shape_; }
        Shape *bool_shape() const { return bool_shape_; }
        Shape *none_shape() const { return none_shape_; }
        Shape *not_implemented_shape() const { return not_implemented_shape_; }
        Shape *ellipsis_shape() const { return ellipsis_shape_; }
        ALWAYSINLINE Shape *shape_for_inline_value(Value value) const
        {
            value.assert_not_vm_sentinel();
            if(value.is_smi())
            {
                return smi_shape_;
            }
            if(value.is_bool())
            {
                return bool_shape_;
            }
            if(value.is_none())
            {
                return none_shape_;
            }
            if(value.is_not_implemented_singleton())
            {
                return not_implemented_shape_;
            }
            if(value.is_ellipsis_singleton())
            {
                return ellipsis_shape_;
            }
            __builtin_unreachable();
        }
        ALWAYSINLINE Shape *shape_for_key(ShapeKey key) const
        {
            assert(key.is_valid());
            if(!key.is_inline())
            {
                return key.shape();
            }

            switch(key.inline_tag())
            {
                case 0:
                    return smi_shape_;
                case value_none:
                    return none_shape_;
                case value_boolean_tag:
                    return bool_shape_;
                case(value_not_implemented & value_tag_mask):
                    return not_implemented_shape_;
                case(value_ellipsis & value_tag_mask):
                    return ellipsis_shape_;
                default:
                    __builtin_unreachable();
            }
        }
        TValue<String> dunder_name(DunderName name) const
        {
            assert(name < DunderName::Count);
            String *value = dunder_names_[static_cast<size_t>(name)];
            assert(value != nullptr);
            return TValue<String>::from_oop(value);
        }
        const OperatorDispatchTable &
        operator_dispatch_table(OperatorDispatchTableId table_id) const
        {
            return operator_dispatch_tables_[static_cast<size_t>(table_id)];
        }
        const OperatorDispatchTable &
        operator_dispatch_table_by_id(uint32_t table_id) const
        {
            assert(table_id <
                   static_cast<uint32_t>(OperatorDispatchTableId::Count));
            return operator_dispatch_table(
                static_cast<OperatorDispatchTableId>(table_id));
        }
        const OperatorStep &operator_dispatch_step_by_id(uint32_t table_id,
                                                         uint8_t row) const
        {
            const OperatorDispatchTable &table =
                operator_dispatch_table_by_id(table_id);
            return table.step(row);
        }
        Expected<CodeObject *>
        clover_function_entry_adapter(ThreadState *thread, uint32_t n_args);
        [[nodiscard]] Expected<CodeObject *> native_module_initializer_layout();

        void install_slice_shapes(ClassObject *cls,
                                  Shape *slice_step_none_shape,
                                  Shape *slice_general_shape)
        {
            assert(cls != nullptr);
            assert(slice_step_none_shape != nullptr);
            assert(slice_general_shape != nullptr);
            assert(slice_step_none_shape->get_class() == cls);
            assert(slice_general_shape->get_class() == cls);
            slice_step_none_shape_ = slice_step_none_shape;
            slice_general_shape_ = slice_general_shape;
        }
        void install_exact_dict_shapes(ClassObject *cls,
                                       Shape *string_key_shape,
                                       Shape *general_shape);

        template <typename T, typename... Args>
        T *make_immortal_internal_raw(Args &&...args)
        {
            size_t size = allocation_size_for<T>(args...);
            char *memory = allocate_immortal(size);
            T *object =
                construct_object_at<T>(memory, std::forward<Args>(args)...);
            object->make_non_moving();
            if constexpr(T::may_initialize_young_references)
                record_new_immortal_owner(object);
            else
                object->set_generation_state(HeapGenerationState::Old);
            return object;
        }

        template <typename T, typename... Args>
        TValue<T> make_immortal_internal_value(Args &&...args)
        {
            return TValue<T>::from_oop(
                make_immortal_internal_raw<T>(std::forward<Args>(args)...));
        }

        template <typename T, typename... Args>
        T *make_immortal_object_raw(Args &&...args)
        {
            static_assert(std::is_base_of_v<Object, T>);
            static_assert(HasNativeLayoutId<T>::value);
            ClassObject *cls = class_for_native_layout(T::native_layout);
            assert(cls != nullptr);
            return make_immortal_internal_raw<T>(cls,
                                                 std::forward<Args>(args)...);
        }

        template <typename T, typename... Args>
        TValue<T> make_immortal_object_value(Args &&...args)
        {
            return TValue<T>::from_oop(
                make_immortal_object_raw<T>(std::forward<Args>(args)...));
        }

    private:
        friend class ThreadState;

        jit::CodeCache *make_code_cache();
        BumpSpace &make_young_space();
        StableHeap *make_stable_heap();
        gc::RememberedSet *make_remembered_set();
        void record_new_immortal_owner(HeapObject *owner);
        void reset_remembered_sets();
        std::vector<StableHeap *> stable_heap_inventory() const;
        void retire_stable_objects();
        template <typename Visitor>
        void visit_collection_roots(Visitor &&add_root);
#if CLOVERVM_VERIFY_REMEMBERED_SETS
        void verify_remembered_sets();
#endif
        using CollectionClock = std::chrono::steady_clock;
        void observe_collection(const gc::CloverHeapAdapter &adapter,
                                CollectionClock::time_point &start);
        void collect(CollectionKind kind);
        void reset_young_spaces();
        void run_minor_collection(CollectionClock::time_point &start);
        void run_full_collection(gc::CollectionSample &sample,
                                 CollectionClock::time_point &start);

        void register_trusted_handler_metadata(TrustedHandlerTarget target,
                                               TrustedHandlerMetadata metadata);

        static constexpr size_t NativeLayoutCount =
            static_cast<size_t>(NativeLayoutId::Count);

        void run_safepoint_callback_for_testing(
            ThreadState *thread, Value accumulator, Value *fp,
            CodeObject *code_object, uint32_t pc_offset,
            const PublishedFrameState &scan_record)
        {
            if(safepoint_callback_for_testing_ != nullptr)
            {
                safepoint_callback_for_testing_(
                    safepoint_callback_context_for_testing_, thread,
                    accumulator, fp, code_object, pc_offset, scan_record);
            }
        }
        void complete_safepoint();

        void install_native_layout_mappings(
            const BuiltinClassDefinition &definition);
        void initialize_operator_dispatch_tables();
        void install_bootstrap_string_class();
        void install_bootstrap_tuple_class(
            const std::vector<BuiltinClassDefinition> &builtin_classes);
        Borrowed<TValue<ModuleObject>> builtin_implementation_module() const
        {
            return builtin_implementation_module_.borrow().unwrap();
        }

        std::vector<BuiltinClassDefinition> initialize_builtin_types();
        void initialize_module_bootstrap(std::span<const std::wstring> argv);
        void initialize_builtins(std::span<const std::wstring> argv);
        char *allocate_immortal(size_t n_bytes);

        struct SafepointRequestsDeleter
        {
            void operator()(SafepointRequests *requests) const noexcept;
        };

        // Keep the mapped poll flag alive through thread and JIT cache
        // teardown.
        std::unique_ptr<SafepointRequests, SafepointRequestsDeleter>
            safepoint_requests_;

        // Slabs unregister before this index is destroyed.
        jit::CodeCacheSlabIndex code_cache_slabs_;
        // Intrinsics have no live adapter slots. Extension handles will
        // require maps in this linked range.
        const ReferenceMapTable native_adapter_maps_{};
        DirectMappedPcCache<ReferenceMapLookup, 1024> reference_map_cache_;

        // Declared before the slab pool so immortal JIT mappings are destroyed
        // after every heap object and thread that may still refer to them.
        std::once_flag stubs_once_;
        std::unique_ptr<jit::AArch64Stubs> stubs_;
        std::optional<jit::JitCodeError> stub_error_;
        std::vector<std::unique_ptr<jit::CodeCache>> jit_code_caches;
        // The slab pool outlives the allocators that use it.
        SlabPool slab_pool;
        std::mutex immortal_allocator_mutex;
        std::unique_ptr<BumpHeap> immortal_allocator;
        gc::CollectionPolicy collection_policy_{*safepoint_requests_};
        CollectionClock::time_point mutator_start_ = CollectionClock::now();
        BumpHeap old_heap{slab_pool, value_collectible_ptr_tag};
        // Thread exit leaves its allocations available to future collections.
        std::vector<std::unique_ptr<BumpSpace>> young_spaces;
        std::vector<std::unique_ptr<StableHeap>> stable_heaps;
        // Retain each thread's records in the VM inventory after thread exit.
        std::vector<std::unique_ptr<gc::RememberedSet>> remembered_sets_;
        gc::RememberedSet *const immortal_remembered_set_ =
            make_remembered_set();
        std::vector<std::unique_ptr<ThreadState>> threads;
        InternStore<std::wstring, String> interned_strings;
        // The only interned validity array is the immutable zero-capacity one.
        WeakValidityCellArrayBacking *const empty_validity_cell_array_backing_ =
            make_immortal_internal_raw<WeakValidityCellArrayBacking>(0u);
        // Populated only during builtin registration; immutable afterward.
        // Interned names and builtin classes have VM lifetime.
        absl::flat_hash_map<String *, ClassObject *> builtin_classes_by_name_;
        ClassObject *type_class_ = nullptr;
        ClassObject *str_class_ = nullptr;
        ClassObject *int_class_ = nullptr;
        ClassObject *bool_class_ = nullptr;
        ClassObject *none_type_class_ = nullptr;
        ClassObject *not_implemented_type_class_ = nullptr;
        ClassObject *ellipsis_type_class_ = nullptr;
        std::array<String *, static_cast<size_t>(DunderName::Count)>
            dunder_names_ = {};
        std::array<std::array<OperatorStep, 7>,
                   static_cast<size_t>(OperatorDispatchTableId::Count)>
            operator_dispatch_steps_ = {};
        std::array<OperatorDispatchTable,
                   static_cast<size_t>(OperatorDispatchTableId::Count)>
            operator_dispatch_tables_ = {};
        mutable std::mutex trusted_handler_registry_mutex_;
        absl::flat_hash_map<TrustedHandlerTarget, TrustedHandlerMetadata>
            trusted_handler_registry_;
        Shape *smi_shape_ = nullptr;
        Shape *bool_shape_ = nullptr;
        Shape *none_shape_ = nullptr;
        Shape *not_implemented_shape_ = nullptr;
        Shape *ellipsis_shape_ = nullptr;
        Shape *str_instance_root_shape_ = nullptr;
        Shape *exact_dict_string_key_shape_ = nullptr;
        // Unlike the string-key root, this clone has no owning class edge.
        Shape *exact_dict_general_shape_ = nullptr;
        Shape *slice_step_none_shape_ = nullptr;
        Shape *slice_general_shape_ = nullptr;
        std::array<ClassObject *, NativeLayoutCount> class_for_native_layouts =
            {};
        std::array<CodeObject *, MaxCloverFunctionEntryAdapterArgs + 1>
            clover_function_entry_adapters = {};
        CodeObject *native_module_initializer_layout_ = nullptr;
        Value range_builtin;
        Member<Optional<TValue<Dict>>> os_error_errno_map_;
        Optional<TValue<Function>> hash_value_helper_function_;
        Optional<TValue<Function>> test_equal_helper_function_;
        std::array<Optional<TValue<Function>>, 4> ordering_helper_functions_;
        Optional<TValue<Function>> enumerate_call_function_;
        Optional<TValue<Function>> iterable_to_exact_tuple_function_;
        Optional<TValue<Function>> iterable_to_exact_list_function_;
        // TODO: Group bootstrap helper handles in a dedicated holder if this
        // collection keeps growing, rather than adding unrelated VM fields.
        Optional<TValue<Function>> bytearray_snapshot_function_;
        Optional<TValue<Function>> dict_insert_if_absent_known_hash_function_;
        Optional<TValue<Function>> call_keyword_error_function_;
        Optional<TValue<Function>> call_keyword_merge_function_;
        Optional<TValue<Function>> call_keyword_mapping_function_;
        Optional<TValue<Function>> call_keyword_add_function_;
        Optional<TValue<Function>> list_extend_function_;
        Optional<TValue<Function>> membership_iter_fallback_function_;
        Optional<TValue<Function>> membership_acquired_iterator_function_;
        Optional<TValue<Function>> membership_sequence_fallback_function_;
        Member<Optional<TValue<ModuleObject>>> global_builtins_module_;
        Member<Optional<TValue<ModuleObject>>> builtin_implementation_module_;
        Member<Optional<TValue<ModuleObject>>> sys_module_;
        Member<Optional<TValue<Dict>>> imported_modules_;
        std::unique_ptr<NativeLibraryHandleCache> native_library_handles_;
        std::optional<SafepointAction> forced_safepoint_action_;
        SafepointCallbackForTesting safepoint_callback_for_testing_ = nullptr;
        void *safepoint_callback_context_for_testing_ = nullptr;
        SafepointTraceObserverForTesting safepoint_trace_observer_for_testing_ =
            nullptr;
        void *safepoint_trace_context_for_testing_ = nullptr;
    };

    inline TValue<String> ThreadState::dunder_name(DunderName name) const
    {
        return machine->dunder_name(name);
    }

    template <typename Visitor>
    void VirtualMachine::visit_persistent_root_slots(Visitor &&visitor)
    {
        visitor(HeapReferenceSlot(&type_class_));
        visitor(HeapReferenceSlot(&str_class_));
        visitor(HeapReferenceSlot(&int_class_));
        visitor(HeapReferenceSlot(&bool_class_));
        visitor(HeapReferenceSlot(&none_type_class_));
        visitor(HeapReferenceSlot(&not_implemented_type_class_));
        visitor(HeapReferenceSlot(&ellipsis_type_class_));
        for(String *&name: dunder_names_)
        {
            visitor(HeapReferenceSlot(&name));
        }
        for(auto &steps: operator_dispatch_steps_)
        {
            for(OperatorStep &step: steps)
            {
                visitor(HeapReferenceSlot(&step.dunder_name));
            }
        }
        visitor(HeapReferenceSlot(&smi_shape_));
        visitor(HeapReferenceSlot(&bool_shape_));
        visitor(HeapReferenceSlot(&none_shape_));
        visitor(HeapReferenceSlot(&not_implemented_shape_));
        visitor(HeapReferenceSlot(&ellipsis_shape_));
        visitor(HeapReferenceSlot(&str_instance_root_shape_));
        visitor(HeapReferenceSlot(&exact_dict_string_key_shape_));
        visitor(HeapReferenceSlot(&exact_dict_general_shape_));
        visitor(HeapReferenceSlot(&slice_step_none_shape_));
        visitor(HeapReferenceSlot(&slice_general_shape_));
        for(ClassObject *&cls: class_for_native_layouts)
        {
            visitor(HeapReferenceSlot(&cls));
        }
        for(CodeObject *&adapter: clover_function_entry_adapters)
        {
            visitor(HeapReferenceSlot(&adapter));
        }
        visitor(HeapReferenceSlot(&native_module_initializer_layout_));
        visitor(HeapReferenceSlot(&range_builtin));
        visitor(HeapReferenceSlot(&os_error_errno_map_));
        visitor(HeapReferenceSlot(&hash_value_helper_function_));
        visitor(HeapReferenceSlot(&test_equal_helper_function_));
        for(auto &helper: ordering_helper_functions_)
        {
            visitor(HeapReferenceSlot(&helper));
        }
        visitor(HeapReferenceSlot(&enumerate_call_function_));
        visitor(HeapReferenceSlot(&iterable_to_exact_tuple_function_));
        visitor(HeapReferenceSlot(&iterable_to_exact_list_function_));
        visitor(HeapReferenceSlot(&bytearray_snapshot_function_));
        visitor(HeapReferenceSlot(&dict_insert_if_absent_known_hash_function_));
        visitor(HeapReferenceSlot(&call_keyword_error_function_));
        visitor(HeapReferenceSlot(&call_keyword_merge_function_));
        visitor(HeapReferenceSlot(&call_keyword_mapping_function_));
        visitor(HeapReferenceSlot(&call_keyword_add_function_));
        visitor(HeapReferenceSlot(&list_extend_function_));
        visitor(HeapReferenceSlot(&membership_iter_fallback_function_));
        visitor(HeapReferenceSlot(&membership_acquired_iterator_function_));
        visitor(HeapReferenceSlot(&membership_sequence_fallback_function_));
        visitor(HeapReferenceSlot(&global_builtins_module_));
        visitor(HeapReferenceSlot(&builtin_implementation_module_));
        visitor(HeapReferenceSlot(&sys_module_));
        visitor(HeapReferenceSlot(&imported_modules_));
    }

    template <auto Target, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics>
    void TrustedHandlerDefinition<Target, Effects, Semantics>::register_with(
        VirtualMachine &vm)
    {
        vm.register_trusted_handler(Target, Effects, Semantics);
    }

    [[noreturn]] void fatal_bootstrap_python_exception(ThreadState *thread,
                                                       const char *context);

    template <typename T>
    T unwrap_bootstrap_expected(VirtualMachine *vm, Expected<T> result,
                                const char *context)
    {
        if(result.has_exception())
        {
            fatal_bootstrap_python_exception(vm->get_default_thread(), context);
        }
        return std::move(result).value();
    }

    inline void unwrap_bootstrap_expected(VirtualMachine *vm,
                                          Expected<void> result,
                                          const char *context)
    {
        if(result.has_exception())
        {
            fatal_bootstrap_python_exception(vm->get_default_thread(), context);
        }
    }

}  // namespace cl

#endif  // CL_VIRTUAL_MACHINE_H
