#ifndef CL_THREAD_STATE_H
#define CL_THREAD_STATE_H

#include <absl/container/flat_hash_map.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "gc/remembered_set.h"
#include "jit/transition_executor.h"
#include "memory/bump_heap.h"
#include "memory/heap_construction.h"
#include "memory/heap_reference_slot.h"
#include "memory/native_layout_registry.h"
#include "memory/safepoint_requests.h"
#include "memory/stable_heap.h"
#include "object_model/member.h"
#include "object_model/shape.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "runtime/exception_object.h"
#include <type_traits>
#include <utility>

namespace cl
{
    namespace jit
    {
        class CodeCache;
    }

    enum class DunderName : uint8_t;
    enum class StartRule;
    enum class LanguageMode;
    struct CompileContinuationInfo;
    struct DispatchTable;
    struct NativeStackWalk;

    class ClassObject;
    class ExceptionObject;
    class Function;
    class ModuleObject;
    class Scope;
    class VirtualMachine;
    class CodeObject;
    class ThreadState;
    namespace root_detail
    {
        class StackOwned;
        class RegisteredOwned;
        template <typename Slot> class RegisteredBorrowedStorage;
    }  // namespace root_detail

    enum class PendingExceptionKind
    {
        None,
        Object,
        StopIteration,
    };

    struct PendingException
    {
        PendingExceptionKind kind = PendingExceptionKind::None;
        Member<Optional<TValue<Exception>>> object;
        Member<Value> stop_iteration_value;

        PendingException();
    };

    struct PublishedFrameState
    {
        static PublishedFrameState idle(Value *sentinel)
        {
            assert(sentinel != nullptr);
            PublishedFrameState record;
            record.frame_pointer = sentinel;
            return record;
        }

        static PublishedFrameState native_frame(Value *fp, Value code)
        {
            return {.frame_pointer = fp,
                    .active_code_object_or_not_present = code};
        }

        static PublishedFrameState
        interpreter(Value *frame_pointer, const uint8_t *resume_pc,
                    CodeObject &code, Value accumulator_or_not_present);

        // Idle state starts at the sentinel. Native publications carry only
        // the frame pointer and code object.
        Value *frame_pointer = nullptr;
        const uint8_t *resume_pc = nullptr;
        Value accumulator_or_not_present = Value::not_present();
        Value active_code_object_or_not_present = Value::not_present();

        // Requires a record for an active frame.
        Value *frame_low() const;
    };

    class ThreadState
    {
    public:
        class ActivationScope
        {
        public:
            explicit ActivationScope(ThreadState *ts)
                : previous_thread(ThreadState::current_thread)
            {
                ThreadState::current_thread = ts;
            }

            ~ActivationScope()
            {
                ThreadState::current_thread = previous_thread;
            }

        private:
            ThreadState *previous_thread;
        };

        // Count outstanding native entries across both tiers. Managed calls
        // and side exits stay within the same scope.
        class ManagedEntryScope
        {
        public:
            explicit ManagedEntryScope(ThreadState *thread) : thread_(thread)
            {
                ++thread_->managed_entry_depth_;
            }

            ManagedEntryScope(const ManagedEntryScope &) = delete;
            ManagedEntryScope &operator=(const ManagedEntryScope &) = delete;

            ~ManagedEntryScope() { --thread_->managed_entry_depth_; }

        private:
            ThreadState *thread_;
        };

        uint64_t managed_entry_depth() const { return managed_entry_depth_; }

        const NativeStackWalk *published_walk() const
        {
            return published_walk_;
        }

        class NoActiveThreadScope
        {
        public:
            NoActiveThreadScope() : previous_thread(ThreadState::current_thread)
            {
                ThreadState::current_thread = nullptr;
            }

            ~NoActiveThreadScope()
            {
                ThreadState::current_thread = previous_thread;
            }

        private:
            ThreadState *previous_thread;
        };

        ~ThreadState();
        ThreadState(const ThreadState &) = delete;
        ThreadState &operator=(const ThreadState &) = delete;

        // Synchronous visit of registered native cells. No chain mutation,
        // managed allocation, safepoints, or reentry during enumeration.
        // Defined in memory/native_root_slots.h.
        template <typename Visitor>
        void visit_native_root_slots(Visitor &&visitor) const;

        // Cached classes/shapes and pending-exception cells only. Interpreter
        // state and scoped native roots have separate enumeration paths.
        template <typename Visitor>
        void visit_persistent_root_slots(Visitor &&visitor);

        // Published accumulator and active code only, not the conservative
        // stack range. Resume must reload a live accumulator after collection.
        template <typename Visitor>
        void visit_published_root_slots(Visitor &&visitor);

        void refresh_class_for_native_layout_cache();
        void cache_class_for_native_layout(NativeLayoutId id, ClassObject *cls);
        void cache_exact_dict_shapes(Shape *string_key_shape,
                                     Shape *general_shape)
        {
            exact_dict_string_key_shape_ = string_key_shape;
            exact_dict_general_shape_ = general_shape;
        }

        [[nodiscard]] Value run_clovervm_code_object(CodeObject *obj);
        DispatchTable *active_dispatch() const { return active_dispatch_; }
        void set_trace_interpreter_instructions(bool enabled);
        Value *trace_interpreter_frame() const
        {
            return trace_interpreter_frame_ptr_;
        }
        void set_trace_interpreter_frame(Value *fp)
        {
            trace_interpreter_frame_ptr_ = fp;
        }
        [[nodiscard]] Value call_value_positional(Value callable,
                                                  const Value *args,
                                                  uint32_t n_args);
        [[nodiscard]] Value call_value_positional(Value callable,
                                                  uint32_t n_args, Value arg0,
                                                  Value arg1);

        [[nodiscard]] Value call_clovervm_function(TValue<Function> function);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1,
                                                   Value arg2);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1,
                                                   Value arg2, Value arg3);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1,
                                                   Value arg2, Value arg3,
                                                   Value arg4);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1,
                                                   Value arg2, Value arg3,
                                                   Value arg4, Value arg5);
        [[nodiscard]] Value call_clovervm_function(TValue<Function> function,
                                                   Value arg0, Value arg1,
                                                   Value arg2, Value arg3,
                                                   Value arg4, Value arg5,
                                                   Value arg6);
        [[nodiscard]] Expected<TValue<SMI>> hash_value(Value value);
        [[nodiscard]] Expected<bool> test_equal(Value left, Value right);
        [[nodiscard]] Value call_clovervm_method(Value receiver,
                                                 TValue<String> name);
        [[nodiscard]] Value
        call_clovervm_method(Value receiver, TValue<String> name, Value arg0);
        [[nodiscard]] Value call_clovervm_method(Value receiver,
                                                 TValue<String> name,
                                                 Value arg0, Value arg1);
        [[nodiscard]] Value call_clovervm_method(Value receiver,
                                                 TValue<String> name,
                                                 Value arg0, Value arg1,
                                                 Value arg2);
        Value *clover_frame_frontier() const;
        Value *clover_frame_sentinel() const
        {
            return clover_frame_sentinel_ptr;
        }
        void publish_native_frame(Value *fp, Value code)
        {
            assert(fp >= clover_stack_begin() && fp <= clover_frame_sentinel());
            assert(fp == clover_frame_sentinel() ? code.is_not_present()
                                                 : code.is_ptr());
            published_frame_ = PublishedFrameState::native_frame(fp, code);
        }
        void link_native_entry_frame(Value *fp, CodeObject *code) const;
        void restore_native_caller(Value *fp);

        const Value *clover_stack_begin() const { return stack.data(); }
        const Value *clover_stack_end() const
        {
            return stack.data() + stack.size();
        }
        ALWAYSINLINE bool safepoint_requested() const
        {
            return safepoint_requests_->pending();
        }
        // Native callers must already have published the managed frame chain.
        // Collection may move objects. Reload live references from traced
        // slots.
        ALWAYSINLINE void poll_safepoint()
        {
            assert(get_active_or_null() == this);
            assert(published_frame_.resume_pc == nullptr);
            if(unlikely(safepoint_requested()))
                service_safepoint();
        }
        void publish_safepoint(const PublishedFrameState &record);
        Value handle_safepoint(Value accumulator, Value *fp, const uint8_t *pc,
                               CodeObject *code_object);
        const PublishedFrameState &published_frame() const
        {
            return published_frame_;
        }

        bool has_pending_exception() const
        {
            return pending_exception.kind != PendingExceptionKind::None;
        }
        PendingExceptionKind pending_exception_kind() const
        {
            return pending_exception.kind;
        }
        void clear_pending_exception()
        {
            pending_exception.kind = PendingExceptionKind::None;
            pending_exception.object = Optional<TValue<Exception>>::none();
            pending_exception.stop_iteration_value = Value::not_present();
        }
        [[nodiscard]] Value
        set_pending_exception_object(TValue<Exception> exception)
        {
            pending_exception.object =
                Optional<TValue<Exception>>::some(exception);
            pending_exception.stop_iteration_value = Value::not_present();
            pending_exception.kind = PendingExceptionKind::Object;
            return Value::exception_marker();
        }
        [[nodiscard]] Value
        set_pending_exception_string(TValue<ClassObject> type,
                                     TValue<String> message);
        [[nodiscard]] Value
        set_pending_exception_string(TValue<ClassObject> type,
                                     const wchar_t *message);
        [[nodiscard]] Value
        set_pending_exception_none(TValue<ClassObject> type);
        [[nodiscard]] Value
        set_pending_builtin_exception_string(const wchar_t *type_name,
                                             TValue<String> message);
        [[nodiscard]] Value
        set_pending_builtin_exception_string(const wchar_t *type_name,
                                             const wchar_t *message);
        [[nodiscard]] Value
        set_pending_builtin_exception_none(const wchar_t *type_name);
        [[nodiscard]] Value set_pending_stop_iteration_no_value()
        {
            pending_exception.object = Optional<TValue<Exception>>::none();
            pending_exception.stop_iteration_value = Value::not_present();
            pending_exception.kind = PendingExceptionKind::StopIteration;
            return Value::exception_marker();
        }
        [[nodiscard]] Value set_pending_stop_iteration_value(Value value);
        TValue<Exception> pending_exception_object() const
        {
            assert(pending_exception.kind == PendingExceptionKind::Object);
            return pending_exception.object.value().value();
        }
        Value pending_stop_iteration_value() const
        {
            assert(pending_exception.kind ==
                   PendingExceptionKind::StopIteration);
            return pending_exception.stop_iteration_value.value();
        }

        static ThreadState *get_active()
        {
            assert(current_thread != nullptr);
            return current_thread;
        }
        static ThreadState *get_active_or_null() { return current_thread; }

        template <typename T, typename... Args>
        T *make_internal_raw(Args &&...args)
        {
            static_assert(std::is_base_of_v<HeapObject, T>);
            static_assert(HasNativeObjectSize<T>::value);
            static_assert(IsRegisteredNativeLayout<T>::value);
            if constexpr(T::mobility == Mobility::Movable)
            {
                return construct_object<T>(young_allocator_,
                                           std::forward<Args>(args)...);
            }
            else
            {
                T *obj = construct_object<T>(*stable_heap_,
                                             std::forward<Args>(args)...);
                obj->make_non_moving();
                if constexpr(T::may_initialize_young_references)
                    remembered_set_->record_new_owner(obj);
                else
                    obj->set_generation_state(HeapGenerationState::Old);
                return obj;
            }
        }

        template <typename T, typename... Args>
        TValue<T> make_internal_value(Args &&...args)
        {
            return TValue<T>::from_oop(
                make_internal_raw<T>(std::forward<Args>(args)...));
        }

        ClassObject *class_for_native_layout(NativeLayoutId id) const
        {
            ClassObject *cls =
                class_for_native_layouts[static_cast<size_t>(id)];
            assert(cls != nullptr);
            return cls;
        }
        Shape *get_exact_string_shape() const
        {
            assert(exact_string_shape_ != nullptr);
            return exact_string_shape_;
        }
        Shape *get_exact_tuple_shape() const
        {
            assert(exact_tuple_shape_ != nullptr);
            return exact_tuple_shape_;
        }
        Shape *get_exact_list_shape() const
        {
            assert(exact_list_shape_ != nullptr);
            return exact_list_shape_;
        }
        Shape *get_exact_dict_string_key_shape() const
        {
            assert(exact_dict_string_key_shape_ != nullptr);
            return exact_dict_string_key_shape_;
        }
        Shape *get_exact_dict_general_shape() const
        {
            assert(exact_dict_general_shape_ != nullptr);
            return exact_dict_general_shape_;
        }
        ALWAYSINLINE Shape *shape_of_value(Value value) const
        {
            value.assert_not_vm_sentinel();
            if(likely(value.is_ptr()))
            {
                Shape *shape = value.get_ptr<Object>()->get_shape();
                assert(shape != nullptr);
                return shape;
            }
            return shape_of_inline_value(value);
        }
        ALWAYSINLINE ClassObject *class_of_value(Value value) const
        {
            return shape_of_value(value)->get_class();
        }
        // Delegates to the VM's immutable canonical builtin class registry.
        ClassObject *class_for_builtin_name(const wchar_t *name) const;
        ModuleObject *make_module_object(TValue<String> name, Value builtins,
                                         Value doc, Value package, Value loader,
                                         Value spec, Value file);
        TValue<ModuleObject> make_main_module(Value file);

        template <typename T, typename... Args>
        T *make_object_raw(Args &&...args)
        {
            static_assert(std::is_base_of_v<Object, T>);
            static_assert(HasNativeLayoutId<T>::value);
            ClassObject *cls = class_for_native_layout(T::native_layout);
            assert(cls != nullptr);
            return make_internal_raw<T>(cls, std::forward<Args>(args)...);
        }

        template <typename T, typename... Args>
        TValue<T> make_object_value(Args &&...args)
        {
            return TValue<T>::from_oop(
                make_object_raw<T>(std::forward<Args>(args)...));
        }

        template <typename T, typename... Args>
        T *make_object_raw_with_initial_shape(Shape *initial_shape,
                                              Args &&...args)
        {
            static_assert(std::is_base_of_v<Object, T>);
            static_assert(HasNativeLayoutId<T>::value);
            assert(initial_shape != nullptr);
            assert(initial_shape->get_class() ==
                   class_for_native_layout(T::native_layout));
            return make_internal_raw<T>(initial_shape,
                                        std::forward<Args>(args)...);
        }

        template <typename T, typename... Args>
        TValue<T> make_object_value_with_initial_shape(Shape *initial_shape,
                                                       Args &&...args)
        {
            return TValue<T>::from_oop(make_object_raw_with_initial_shape<T>(
                initial_shape, std::forward<Args>(args)...));
        }

        Expected<CodeObject *> compile(const wchar_t *str,
                                       StartRule start_rule);
        Expected<CodeObject *> compile(const wchar_t *str, StartRule start_rule,
                                       const wchar_t *main_file);
        Expected<CodeObject *> compile_in_module(
            const wchar_t *str, StartRule start_rule, ModuleObject *module,
            LanguageMode language_mode,
            CompileContinuationInfo *compile_continuation_info = nullptr);

        YoungBumpAllocator &young_allocator_for_testing()
        {
            return young_allocator_;
        }
        gc::RememberedSet &remembered_set() { return *remembered_set_; }
        VirtualMachine *get_machine() const { return machine; }
        inline TValue<String> dunder_name(DunderName name) const;
        jit::CodeCache &code_cache() const
        {
            assert(code_cache_ != nullptr);
            return *code_cache_;
        }
        jit::TransitionExecutionContext &transition_execution_context()
        {
            return transition_execution_context_;
        }
        const jit::TransitionExecutionContext &
        transition_execution_context() const
        {
            return transition_execution_context_;
        }

        static constexpr size_t young_cursor_offset()
        {
            static_assert(std::is_standard_layout_v<YoungBumpAllocator>);
            return offsetof(ThreadState, young_allocator_) +
                   YoungBumpAllocator::cursor_offset();
        }
        static constexpr size_t transition_execution_context_offset();

    private:
        template <typename ArgumentAt>
        [[nodiscard]] Value
        call_value_with_positional_arguments(Value callable, uint32_t n_args,
                                             ArgumentAt argument_at);
        friend class VirtualMachine;
        friend class root_detail::StackOwned;
        friend class root_detail::RegisteredOwned;
        template <typename Slot>
        friend class root_detail::RegisteredBorrowedStorage;

        class StackWalkScope;
        NOINLINE void service_safepoint();
        void register_root(void *address);
        void unregister_root(void *address);
        bool native_roots_empty() const
        {
            return !stack_roots_ && registered_roots_.empty();
        }

        // Every live thread must be in the VM's root inventory.
        ThreadState(VirtualMachine *_machine, jit::CodeCache *_code_cache);

        [[nodiscard]] Value
        call_clovervm_function_with_args(TValue<Function> function,
                                         const Value *args, uint32_t n_args);
        [[nodiscard]] Value call_clovervm_method_with_args(Value receiver,
                                                           TValue<String> name,
                                                           const Value *args,
                                                           uint32_t n_args);
        NOINLINE Shape *shape_of_inline_value(Value value) const;

        jit::TransitionExecutionContext transition_execution_context_;
        YoungBumpAllocator young_allocator_;
        VirtualMachine *machine;
        jit::CodeCache *code_cache_;
        SafepointRequests *safepoint_requests_;

        StableHeap *stable_heap_;
        gc::RememberedSet *remembered_set_;
        std::array<ClassObject *, static_cast<size_t>(NativeLayoutId::Count)>
            class_for_native_layouts = {};
        Shape *exact_string_shape_ = nullptr;
        Shape *exact_tuple_shape_ = nullptr;
        Shape *exact_list_shape_ = nullptr;
        Shape *exact_dict_string_key_shape_ = nullptr;
        Shape *exact_dict_general_shape_ = nullptr;

        std::vector<Value> stack;
        uint64_t managed_entry_depth_ = 0;
        const NativeStackWalk *published_walk_ = nullptr;
        PendingException pending_exception;
        // Current at a native boundary or a committed safepoint.
        PublishedFrameState published_frame_;
        root_detail::StackOwned *stack_roots_ = nullptr;
        DispatchTable *active_dispatch_;
        Value *trace_interpreter_frame_ptr_ = nullptr;
        // Permanent root frame for this thread's Clover frame chain.
        Value *clover_frame_sentinel_ptr = nullptr;

        absl::flat_hash_map<void *, size_t> registered_roots_;

        static constinit thread_local ThreadState *current_thread;
    };

    constexpr size_t ThreadState::transition_execution_context_offset()
    {
        return offsetof(ThreadState, transition_execution_context_);
    }

    static_assert(std::is_standard_layout_v<ThreadState>);
    static_assert(ThreadState::transition_execution_context_offset() == 0);

    template <typename Visitor>
    void ThreadState::visit_persistent_root_slots(Visitor &&visitor)
    {
        for(ClassObject *&cls: class_for_native_layouts)
        {
            visitor(HeapReferenceSlot(&cls));
        }
        visitor(HeapReferenceSlot(&exact_string_shape_));
        visitor(HeapReferenceSlot(&exact_tuple_shape_));
        visitor(HeapReferenceSlot(&exact_list_shape_));
        visitor(HeapReferenceSlot(&exact_dict_string_key_shape_));
        visitor(HeapReferenceSlot(&exact_dict_general_shape_));
        visitor(HeapReferenceSlot(&pending_exception.object));
        visitor(HeapReferenceSlot(&pending_exception.stop_iteration_value));
    }

    template <typename Visitor>
    void ThreadState::visit_published_root_slots(Visitor &&visitor)
    {
        visitor(
            HeapReferenceSlot(&published_frame_.accumulator_or_not_present));
        visitor(HeapReferenceSlot(
            &published_frame_.active_code_object_or_not_present));
    }

    inline ThreadState *active_thread() { return ThreadState::get_active(); }

    template <typename T, typename... Args> T *make_internal_raw(Args &&...args)
    {
        return active_thread()->make_internal_raw<T>(
            std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    TValue<T> make_object_value(Args &&...args)
    {
        return active_thread()->make_object_value<T>(
            std::forward<Args>(args)...);
    }

}  // namespace cl

#endif  // CL_THREAD_STATE_H
