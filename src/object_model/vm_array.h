#ifndef CL_VM_ARRAY_H
#define CL_VM_ARRAY_H

#include "gc/write_barrier.h"
#include "object_model/heap_ptr.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "object_model/vm_array_backing.h"
#include "runtime/fatal.h"
#include "runtime/thread_state.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace cl
{
    namespace detail
    {
        template <typename T> ALWAYSINLINE T *assume_not_null(T *ptr)
        {
            if(unlikely(ptr == nullptr))
            {
                __builtin_unreachable();
            }
            return ptr;
        }

        inline size_t checked_array_size(size_t size)
        {
            if(unlikely(size > static_cast<size_t>(value_smi_max)))
            {
                fatal("VM array size exceeds SMI range");
            }
            return size;
        }

        inline size_t grown_capacity(size_t current_capacity,
                                     size_t minimum_capacity)
        {
            size_t grown;
            if(current_capacity == 0)
            {
                grown = 1;
            }
            else if(unlikely(current_capacity >
                             static_cast<size_t>(value_smi_max) / 2))
            {
                grown = static_cast<size_t>(value_smi_max);
            }
            else
            {
                grown = current_capacity * 2;
            }
            if(grown < minimum_capacity)
            {
                grown = minimum_capacity;
            }
            return checked_array_size(grown);
        }
    }  // namespace detail

    template <typename T> class RawArray
    {
    private:
        static_assert(std::is_standard_layout_v<T>);
        static_assert(std::is_trivially_copyable_v<T>);
        static_assert(std::is_trivially_destructible_v<T>);
        static_assert(alignof(T) <= alignof(std::max_align_t));

        using Backing = RawArrayBacking;
        static_assert(std::is_trivially_destructible_v<Backing>);

        static size_t storage_size_for_capacity(size_t capacity)
        {
            assert(capacity >= 1);
            return sizeof(T) * capacity;
        }

    public:
        static constexpr uint64_t embedded_value_count = 3;

        using value_type = T;
        using size_type = size_t;
        using iterator = T *;
        using const_iterator = const T *;

        RawArray()
            : size_value(TValue<SMI>::from_smi(0)),
              capacity_value(TValue<SMI>::from_smi(0)), backing(nullptr)
        {
        }

        RawArray(ThreadState *thread, HeapObject *owner, size_t count)
            : RawArray()
        {
            resize(thread, owner, count);
        }

        RawArray(ThreadState *thread, HeapObject *owner, size_t count,
                 const T &value)
            : RawArray()
        {
            resize(thread, owner, count, value);
        }

        RawArray(const RawArray &) = delete;
        RawArray &operator=(const RawArray &) = delete;
        RawArray(RawArray &&) = delete;
        RawArray &operator=(RawArray &&) = delete;

        size_t size() const { return static_cast<size_t>(len().extract()); }

        TValue<SMI> len() const { return size_value.value(); }

        size_t capacity() const
        {
            return static_cast<size_t>(capacity_value.extract());
        }

        bool empty() const { return size() == 0; }

        // Elements belong to the backing object, not to this wrapper.
        template <typename Visitor>
        void visit_strong_reference_slots(Visitor &&visitor)
        {
            visitor(HeapReferenceSlot(&backing));
        }

        T *data()
        {
            if(backing == nullptr)
            {
                return nullptr;
            }
            T *storage = storage_data();
            return empty() ? storage : std::launder(storage);
        }

        const T *data() const
        {
            if(backing == nullptr)
            {
                return nullptr;
            }
            const T *storage = storage_data();
            return empty() ? storage : std::launder(storage);
        }

        iterator begin() { return data(); }
        const_iterator begin() const { return data(); }
        iterator end() { return data() + size(); }
        const_iterator end() const { return data() + size(); }

        T &get(size_t idx) { return (*this)[idx]; }
        T &operator[](size_t idx)
        {
            assert(idx < size());
            return non_empty_data()[idx];
        }

        const T &get(size_t idx) const { return (*this)[idx]; }
        const T &operator[](size_t idx) const
        {
            assert(idx < size());
            return non_empty_data()[idx];
        }

        T &front()
        {
            assert(!empty());
            return (*this)[0];
        }

        const T &front() const
        {
            assert(!empty());
            return (*this)[0];
        }

        T &back()
        {
            assert(!empty());
            return (*this)[size() - 1];
        }

        const T &back() const
        {
            assert(!empty());
            return (*this)[size() - 1];
        }

        void clear() { set_size(0); }

        void reserve(ThreadState *thread, HeapObject *owner,
                     size_t new_capacity)
        {
            size_t requested_capacity =
                detail::checked_array_size(new_capacity);
            if(requested_capacity <= capacity())
            {
                return;
            }

            size_t storage_size = storage_size_for_capacity(requested_capacity);
            Backing *new_backing =
                thread->make_internal_raw<Backing>(storage_size);
            T *new_data = storage_data(new_backing);
            size_t current_size = size();
            for(size_t idx = 0; idx < current_size; ++idx)
            {
                std::construct_at(new_data + idx, (*this)[idx]);
            }

            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, owner, this, &RawArray::backing, new_backing);
            set_capacity(requested_capacity);
        }

        void resize(ThreadState *thread, HeapObject *owner, size_t new_size)
        {
            resize(thread, owner, new_size, T());
        }

        void resize(ThreadState *thread, HeapObject *owner, size_t new_size,
                    const T &value)
        {
            size_t requested_size = detail::checked_array_size(new_size);
            size_t current_size = size();
            if(requested_size < current_size)
            {
                set_size(requested_size);
                return;
            }

            reserve(thread, owner, requested_size);
            T *storage = storage_data();
            while(current_size < requested_size)
            {
                std::construct_at(storage + current_size, value);
                ++current_size;
            }
            set_size(current_size);
        }

        void assign(ThreadState *thread, HeapObject *owner, size_t count,
                    const T &value)
        {
            size_t requested_size = detail::checked_array_size(count);
            reserve(thread, owner, requested_size);
            T *storage = storage_data();
            for(size_t idx = 0; idx < requested_size; ++idx)
            {
                std::construct_at(storage + idx, value);
            }
            set_size(requested_size);
        }

        void copy_from(ThreadState *thread, HeapObject *owner,
                       const RawArray<T> &other)
        {
            resize(thread, owner, other.size());
            for(size_t idx = 0; idx < other.size(); ++idx)
            {
                set(idx, other[idx]);
            }
        }

        void set(size_t idx, const T &value)
        {
            assert(idx < size());
            data()[idx] = value;
        }

        template <typename... Args>
        T &emplace_back(ThreadState *thread, HeapObject *owner, Args &&...args)
        {
            size_t current_size = size();
            if(current_size == capacity())
            {
                reserve(thread, owner,
                        detail::grown_capacity(capacity(), current_size + 1));
            }

            std::construct_at(storage_data() + current_size,
                              std::forward<Args>(args)...);
            set_size(current_size + 1);
            return back();
        }

        void push_back(ThreadState *thread, HeapObject *owner, const T &value)
        {
            emplace_back(thread, owner, value);
        }

    private:
        void set_size(size_t new_size)
        {
            size_value = TValue<SMI>::from_smi(static_cast<int64_t>(new_size));
        }

        void set_capacity(size_t new_capacity)
        {
            capacity_value =
                TValue<SMI>::from_smi(static_cast<int64_t>(new_capacity));
        }

        Backing *backing_ptr() { return backing.extract(); }
        const Backing *backing_ptr() const { return backing.extract(); }

        static T *storage_data(Backing *array_backing)
        {
            return reinterpret_cast<T *>(array_backing->bytes);
        }

        static const T *storage_data(const Backing *array_backing)
        {
            return reinterpret_cast<const T *>(array_backing->bytes);
        }

        T *storage_data()
        {
            return backing == nullptr ? nullptr : storage_data(backing_ptr());
        }

        const T *storage_data() const
        {
            return backing == nullptr ? nullptr : storage_data(backing_ptr());
        }

        T *non_empty_data() { return detail::assume_not_null(data()); }

        const T *non_empty_data() const
        {
            return detail::assume_not_null(data());
        }

        Member<TValue<SMI>> size_value;
        Member<TValue<SMI>> capacity_value;
        MemberHeapPtr<Backing> backing;
    };

    template <typename T> class ValueArray
    {
    private:
        static_assert(std::is_standard_layout_v<T>);
        static_assert(std::is_trivially_destructible_v<T>);
        static_assert(!std::is_base_of_v<HeapObject, T>);
        static_assert(alignof(T) <= alignof(Value));
        static_assert(sizeof(T) % sizeof(Value) == 0);

        static constexpr size_t values_per_element = sizeof(T) / sizeof(Value);
        using Backing = ValueArrayBacking;
        static_assert(std::is_trivially_destructible_v<Backing>);

        static size_t value_cell_count_for_capacity(size_t capacity)
        {
            if(unlikely(capacity > static_cast<size_t>(value_smi_max) /
                                       values_per_element))
            {
                fatal("VM value array backing cell count exceeds SMI range");
            }
            return capacity * values_per_element;
        }

    public:
        static constexpr uint64_t embedded_value_count = 3;

        using value_type = T;
        using size_type = size_t;
        using const_iterator = const T *;

        ValueArray()
            : size_value(TValue<SMI>::from_smi(0)),
              capacity_value(TValue<SMI>::from_smi(0)), backing(nullptr)
        {
        }

        ValueArray(ThreadState *thread, HeapObject *owner, size_t count)
            : ValueArray()
        {
            resize(thread, owner, count);
        }

        ValueArray(ThreadState *thread, HeapObject *owner, size_t count,
                   const T &value)
            : ValueArray()
        {
            resize(thread, owner, count, value);
        }

        ValueArray(const ValueArray &) = delete;
        ValueArray &operator=(const ValueArray &) = delete;
        ValueArray(ValueArray &&) = delete;
        ValueArray &operator=(ValueArray &&) = delete;

        // Transfer storage between heap-owned arrays without copying elements.
        void swap(ThreadState *thread, HeapObject *owner, ValueArray &other,
                  HeapObject *other_owner)
        {
            Backing *saved_backing = backing.get();
            auto saved_size = size_value.value();
            auto saved_capacity = capacity_value.value();
            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, owner, this, &ValueArray::backing, other.backing.get());
            size_value = other.size_value;
            capacity_value = other.capacity_value;
            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, other_owner, &other, &ValueArray::backing,
                saved_backing);
            other.size_value = saved_size;
            other.capacity_value = saved_capacity;
        }

        size_t size() const { return static_cast<size_t>(len().extract()); }

        TValue<SMI> len() const { return size_value.value(); }

        size_t capacity() const
        {
            return static_cast<size_t>(capacity_value.extract());
        }

        bool empty() const { return size() == 0; }

        // Elements belong to the backing object, not to this wrapper.
        template <typename Visitor>
        void visit_strong_reference_slots(Visitor &&visitor)
        {
            visitor(HeapReferenceSlot(&backing));
        }

        const T *data() const
        {
            if(backing == nullptr)
            {
                return nullptr;
            }
            const T *storage = storage_data();
            return empty() ? storage : std::launder(storage);
        }

        const_iterator begin() const { return data(); }
        const_iterator end() const { return data() + size(); }

        const T get(size_t idx) const { return (*this)[idx]; }

        const T operator[](size_t idx) const
        {
            assert(idx < size());
            return non_empty_data()[idx];
        }

        const T front() const
        {
            assert(!empty());
            return (*this)[0];
        }

        const T back() const
        {
            assert(!empty());
            return (*this)[size() - 1];
        }

        void clear()
        {
            clear_elements(0, size());
            set_size(0);
        }

        void reserve(ThreadState *thread, HeapObject *owner,
                     size_t new_capacity)
        {
            size_t requested_capacity =
                detail::checked_array_size(new_capacity);
            if(requested_capacity <= capacity())
            {
                return;
            }

            size_t cell_count =
                value_cell_count_for_capacity(requested_capacity);
            Backing *new_backing =
                thread->make_internal_raw<Backing>(cell_count);
            std::memset(new_backing->elements, 0, sizeof(Value) * cell_count);

            T *new_data = storage_data(new_backing);
            size_t current_size = size();
            // GC-invariant: Fresh array backings are allocated young.
            for(size_t idx = 0; idx < current_size; ++idx)
            {
                std::construct_at(new_data + idx, (*this)[idx]);
            }

            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, owner, this, &ValueArray::backing, new_backing);
            set_capacity(requested_capacity);
        }

        void resize(ThreadState *thread, HeapObject *owner, size_t new_size)
        {
            static_assert(std::is_default_constructible_v<T>);
            resize(thread, owner, new_size, T());
        }

        void resize(ThreadState *thread, HeapObject *owner, size_t new_size,
                    const T value)
        {
            size_t requested_size = detail::checked_array_size(new_size);
            size_t current_size = size();
            if(requested_size < current_size)
            {
                clear_elements(requested_size, current_size);
                set_size(requested_size);
                return;
            }

            if(requested_size == current_size)
                return;
            reserve(thread, owner, requested_size);
            auto *storage = backing_ptr();
            if constexpr(std::is_same_v<T, Value>)
                ensure_write_barrier<BarrierStrategy::ChildFirst>(
                    thread, storage, value);
            else
                ensure_write_barrier(thread, storage);
            T *data = storage_data(storage);
            while(current_size < requested_size)
            {
                std::construct_at(data + current_size, value);
                ++current_size;
            }
            set_size(current_size);
        }

        void set(ThreadState *thread, size_t idx, const T &value)
        {
            assert(idx < size());
            auto *storage = backing_ptr();
            if constexpr(std::is_same_v<T, Value>)
                ensure_write_barrier<BarrierStrategy::ChildFirst>(
                    thread, storage, value);
            else
                ensure_write_barrier(thread, storage);
            std::construct_at(storage_data(storage) + idx, value);
        }

        void copy_from(ThreadState *thread, HeapObject *owner,
                       const ValueArray<T> &other)
        {
            resize(thread, owner, other.size());
            for(size_t idx = 0; idx < other.size(); ++idx)
            {
                set(thread, idx, other[idx]);
            }
        }

        [[nodiscard]] bool try_write_value_member(size_t idx, Value T::*member,
                                                  Value value)
        {
            assert(idx < size());
            auto *storage = backing_ptr();
            if(needs_write_barrier(storage, value))
                return false;
            T *element = std::launder(storage_data(storage)) + idx;
            element->*member = value;
            return true;
        }

        // The fast path already established that the child is young.
        void write_value_member_slow(ThreadState *thread, size_t idx,
                                     Value T::*member, Value value)
        {
            assert(idx < size());
            auto *storage = backing_ptr();
            assert(needs_write_barrier(storage, value));
            ensure_write_barrier(thread, storage);
            T *element = std::launder(storage_data(storage)) + idx;
            element->*member = value;
        }

        template <typename... Args>
        const T emplace_back(ThreadState *thread, HeapObject *owner,
                             Args &&...args)
        {
            size_t current_size = size();
            if(current_size == capacity())
            {
                reserve(thread, owner,
                        detail::grown_capacity(capacity(), current_size + 1));
            }

            auto *storage = backing_ptr();
            T *slot = storage_data(storage) + current_size;
            if constexpr(std::is_same_v<T, Value>)
            {
                const Value value(std::forward<Args>(args)...);
                ensure_write_barrier<BarrierStrategy::ChildFirst>(
                    thread, storage, value);
                slot = std::construct_at(slot, value);
            }
            else
            {
                ensure_write_barrier(thread, storage);
                slot = std::construct_at(slot, std::forward<Args>(args)...);
            }
            set_size(current_size + 1);
            return *slot;
        }

        void push_back(ThreadState *thread, HeapObject *owner, const T &value)
        {
            emplace_back(thread, owner, value);
        }

    private:
        static Value *element_cells(T *element)
        {
            return reinterpret_cast<Value *>(element);
        }

        T *mutable_data()
        {
            if(backing == nullptr)
            {
                return nullptr;
            }
            T *storage = storage_data();
            return empty() ? storage : std::launder(storage);
        }

        static void clear_element(T *element)
        {
            Value *cells = element_cells(element);
            for(size_t idx = 0; idx < values_per_element; ++idx)
            {
                cells[idx] = Value::from_smi(0);
            }
        }

        void clear_elements(size_t start_idx, size_t end_idx)
        {
            if(backing == nullptr)
            {
                return;
            }

            for(size_t idx = start_idx; idx < end_idx; ++idx)
            {
                clear_element(mutable_non_empty_data() + idx);
            }
        }

        void set_size(size_t new_size)
        {
            size_value = TValue<SMI>::from_smi(static_cast<int64_t>(new_size));
        }

        void set_capacity(size_t new_capacity)
        {
            capacity_value =
                TValue<SMI>::from_smi(static_cast<int64_t>(new_capacity));
        }

        Backing *backing_ptr() { return backing.extract(); }
        const Backing *backing_ptr() const { return backing.extract(); }

        static T *storage_data(Backing *array_backing)
        {
            return reinterpret_cast<T *>(array_backing->elements);
        }

        static const T *storage_data(const Backing *array_backing)
        {
            return reinterpret_cast<const T *>(array_backing->elements);
        }

        T *storage_data()
        {
            return backing == nullptr ? nullptr : storage_data(backing_ptr());
        }

        const T *storage_data() const
        {
            return backing == nullptr ? nullptr : storage_data(backing_ptr());
        }

        const T *non_empty_data() const
        {
            return detail::assume_not_null(data());
        }

        T *mutable_non_empty_data()
        {
            return detail::assume_not_null(mutable_data());
        }

        Member<TValue<SMI>> size_value;
        Member<TValue<SMI>> capacity_value;
        MemberHeapPtr<Backing> backing;
    };

    template <typename T> class HeapPtrArray
    {
    private:
        static_assert(std::is_base_of_v<HeapObject, T>);

        using Backing = HeapPtrArrayBacking;
        static_assert(std::is_trivially_destructible_v<Backing>);

    public:
        static constexpr uint64_t embedded_value_count = 3;

        using value_type = T *;
        using size_type = size_t;
        using const_iterator = T *const *;

        HeapPtrArray()
            : size_value(TValue<SMI>::from_smi(0)),
              capacity_value(TValue<SMI>::from_smi(0)), backing(nullptr)
        {
        }

        HeapPtrArray(ThreadState *thread, HeapObject *owner, size_t count)
            : HeapPtrArray()
        {
            resize(thread, owner, count);
        }

        HeapPtrArray(const HeapPtrArray &) = delete;
        HeapPtrArray &operator=(const HeapPtrArray &) = delete;
        HeapPtrArray(HeapPtrArray &&) = delete;
        HeapPtrArray &operator=(HeapPtrArray &&) = delete;

        size_t size() const { return static_cast<size_t>(len().extract()); }

        TValue<SMI> len() const { return size_value.value(); }

        size_t capacity() const
        {
            return static_cast<size_t>(capacity_value.extract());
        }

        bool empty() const { return size() == 0; }

        T *const *data() const
        {
            return backing == nullptr
                       ? nullptr
                       : reinterpret_cast<T *const *>(backing_ptr()->elements);
        }

        const_iterator begin() const { return data(); }
        const_iterator end() const { return data() + size(); }

        T *get(size_t idx) const { return (*this)[idx]; }

        T *operator[](size_t idx) const
        {
            assert(idx < size());
            return non_empty_data()[idx];
        }

        T *front() const
        {
            assert(!empty());
            return (*this)[0];
        }

        T *back() const
        {
            assert(!empty());
            return (*this)[size() - 1];
        }

        void clear()
        {
            clear_elements(0, size());
            set_size(0);
        }

        void reserve(ThreadState *thread, HeapObject *owner,
                     size_t new_capacity)
        {
            size_t requested_capacity =
                detail::checked_array_size(new_capacity);
            if(requested_capacity <= capacity())
            {
                return;
            }

            Backing *new_backing =
                thread->make_internal_raw<Backing>(requested_capacity);
            std::memset(new_backing->elements, 0,
                        sizeof(HeapObject *) * requested_capacity);

            T **new_data = reinterpret_cast<T **>(new_backing->elements);
            size_t current_size = size();
            for(size_t idx = 0; idx < current_size; ++idx)
            {
                // GC-invariant: Fresh array backings are allocated young.
                new_data[idx] = data()[idx];
            }

            barrier_store<BarrierStrategy::OwnerFirst>(
                thread, owner, this, &HeapPtrArray::backing, new_backing);
            set_capacity(requested_capacity);
        }

        void resize(ThreadState *thread, HeapObject *owner, size_t new_size)
        {
            size_t requested_size = detail::checked_array_size(new_size);
            size_t current_size = size();
            if(requested_size < current_size)
            {
                clear_elements(requested_size, current_size);
                set_size(requested_size);
                return;
            }

            reserve(thread, owner, requested_size);
            while(current_size < requested_size)
            {
                mutable_non_empty_data()[current_size] = nullptr;
                ++current_size;
            }
            set_size(current_size);
        }

        void set(ThreadState *thread, size_t idx, T *value)
        {
            assert(idx < size());
            store(thread, idx, value);
        }

        void push_back(ThreadState *thread, HeapObject *owner, T *value)
        {
            size_t current_size = size();
            if(current_size == capacity())
            {
                reserve(thread, owner,
                        detail::grown_capacity(capacity(), current_size + 1));
            }

            store(thread, current_size, value);
            set_size(current_size + 1);
        }

        // During tracing we only remove edges or move them within this backing.
        template <typename Predicate> void compact_for_gc(Predicate discard)
        {
            if(empty())
                return;
            auto *first = mutable_non_empty_data();
            auto *last = first + size();
            auto *end = std::remove_if(first, last, discard);
            if(end != last)
            {
                clear_elements(end - first, size());
                set_size(end - first);
            }
        }

    private:
        void store(ThreadState *thread, size_t idx, T *value)
        {
            auto *storage = backing_ptr();
            ensure_write_barrier<BarrierStrategy::OwnerFirst>(thread, storage,
                                                              value);
            storage->elements[idx] = value;
        }

        T **mutable_data()
        {
            return backing == nullptr
                       ? nullptr
                       : reinterpret_cast<T **>(backing_ptr()->elements);
        }

        void clear_elements(size_t start_idx, size_t end_idx)
        {
            if(backing == nullptr)
            {
                return;
            }

            T **items = mutable_non_empty_data();
            for(size_t idx = start_idx; idx < end_idx; ++idx)
            {
                items[idx] = nullptr;
            }
        }

        void set_size(size_t new_size)
        {
            size_value = TValue<SMI>::from_smi(static_cast<int64_t>(new_size));
        }

        void set_capacity(size_t new_capacity)
        {
            capacity_value =
                TValue<SMI>::from_smi(static_cast<int64_t>(new_capacity));
        }

        Backing *backing_ptr() { return backing.extract(); }
        const Backing *backing_ptr() const { return backing.extract(); }

        T *const *non_empty_data() const
        {
            return detail::assume_not_null(data());
        }

        T **mutable_non_empty_data()
        {
            return detail::assume_not_null(mutable_data());
        }

        Member<TValue<SMI>> size_value;
        Member<TValue<SMI>> capacity_value;
        MemberHeapPtr<Backing> backing;
    };

}  // namespace cl

#endif  // CL_VM_ARRAY_H
