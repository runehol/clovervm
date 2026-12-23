#ifndef CL_LIST_H
#define CL_LIST_H

#include "object_model/builtin_class_registry.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "object_model/vm_array.h"
#include <cstddef>
#include <cstdint>

namespace cl
{
    class Function;
    class ModuleObject;
    class Tuple;
    struct NormalizedNonstridedSlice;
    struct NormalizedGeneralSlice;

    class List : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout = NativeLayoutId::List;

        explicit List(ClassObject *cls) : Object(cls, native_layout) {}
        List(ClassObject *cls, ThreadState *thread, size_t size);

        size_t size() const { return items.size(); }
        bool empty() const { return items.empty(); }
        void reserve(ThreadState *thread, size_t capacity)
        {
            items.reserve(thread, this, capacity);
        }
        void clear()
        {
            if(!empty())
                sort_mutated_ = true;
            items.clear();
        }

        Value item_unchecked(size_t idx) const { return items[idx]; }
        void set_item_unchecked(ThreadState *thread, size_t idx, Value value)
        {
            value.assert_not_vm_sentinel();
            sort_mutated_ = true;
            items.set(thread, idx, value);
        }
        void insert_item_unchecked(ThreadState *thread, size_t idx,
                                   Value value);
        // Returns a borrowed Value. Interpreter callers immediately place the
        // result on the stack/accumulator, which keeps it rooted after the list
        // releases its slot ownership.
        Value pop_item_unchecked(ThreadState *thread, size_t idx);
        void append(ThreadState *thread, Value value)
        {
            value.assert_not_vm_sentinel();
            sort_mutated_ = true;
            items.push_back(thread, this, value);
        }
        [[nodiscard]] TValue<List> copy(ThreadState *thread) const;
        [[nodiscard]] TValue<Tuple> to_tuple(ThreadState *thread) const;
        void extend_from_list(ThreadState *thread, const List *other);
        void extend_from_tuple(ThreadState *thread, const Tuple *other);
        void reverse(ThreadState *thread);
        // The trusted Python helper owns the generic algorithm; List owns the
        // detached backing, mutation state, and unconditional restoration.
        [[nodiscard]] Value sort(ThreadState *thread, Value key,
                                 TValue<Function> sort_items, bool reverse);
        [[nodiscard]] static Value repeat(ThreadState *thread,
                                          TValue<List> source, int64_t count);
        [[nodiscard]] TValue<List> concat(ThreadState *thread,
                                          const List *other) const;

        [[nodiscard]] Value get_item(ThreadState *thread, int64_t py_idx) const;
        [[nodiscard]] TValue<List>
        get_slice(ThreadState *thread,
                  const NormalizedNonstridedSlice &slice) const;
        [[nodiscard]] TValue<List>
        get_slice(ThreadState *thread,
                  const NormalizedGeneralSlice &slice) const;
        [[nodiscard]] Value set_item(ThreadState *thread, int64_t py_idx,
                                     Value value);
        [[nodiscard]] Value set_slice(ThreadState *thread,
                                      const NormalizedNonstridedSlice &slice,
                                      const List *replacement);
        [[nodiscard]] Value set_slice(ThreadState *thread,
                                      const NormalizedGeneralSlice &slice,
                                      const List *replacement);
        void insert_item(ThreadState *thread, int64_t py_idx, Value value);
        // Returns a borrowed Value. Interpreter callers immediately place the
        // result on the stack/accumulator, which keeps it rooted after the list
        // releases its slot ownership.
        [[nodiscard]] Value pop_item(ThreadState *thread, int64_t py_idx = -1);

    private:
        [[nodiscard]] TValue<List> copy_slice(ThreadState *thread,
                                              int64_t start, int64_t step,
                                              size_t count) const;
        [[nodiscard]] Value set_slice_resized(ThreadState *thread, size_t start,
                                              size_t removed,
                                              const List *replacement);
        size_t wrap_index(int64_t py_idx) const;
        [[nodiscard]] Value check_index(ThreadState *thread, size_t idx) const;
        size_t normalize_insertion_index(int64_t py_idx) const;

        void swap_items(ThreadState *thread, List *other)
        {
            items.swap(thread, this, other->items, other);
        }

        ValueArray<Value> items;
        // Successful writes set this even if their net size change is zero.
        // Each sort saves/restores the enclosing invocation's mutation state.
        bool sort_mutated_ = false;

    public:
        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(
            List, Object, ValueArray<Value>::embedded_value_count);
        CL_DECLARE_STATIC_OBJECT_SIZE(List);
    };

    class VirtualMachine;
    BuiltinClassDefinition make_list_class(VirtualMachine *vm);
    [[nodiscard]] TValue<List> allocate_default_list(ThreadState *thread,
                                                     TValue<ClassObject> cls);
    void install_list_class_methods(VirtualMachine *vm);
    void install_list_python_methods(VirtualMachine *vm,
                                     ModuleObject *implementation_module);

}  // namespace cl

#endif  // CL_LIST_H
