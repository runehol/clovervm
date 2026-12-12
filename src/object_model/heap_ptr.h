#ifndef CL_HEAP_PTR_H
#define CL_HEAP_PTR_H

#include "object_model/heap_object.h"
#include "object_model/value_tags.h"
#include <cstddef>
#include <cstdint>

namespace cl
{
    static inline bool heap_ptr_is_refcounted(HeapObject *obj)
    {
        return (reinterpret_cast<uintptr_t>(obj) & value_ptr_mask) ==
               value_refcounted_ptr_tag;
    }

    static inline bool heap_ptr_is_interned(HeapObject *obj)
    {
        return (reinterpret_cast<uintptr_t>(obj) & value_ptr_mask) ==
               value_interned_ptr_tag;
    }

    template <typename T> class HeapPtr
    {
    public:
        HeapPtr() : ptr_(nullptr) {}
        HeapPtr(std::nullptr_t) : ptr_(nullptr) {}
        HeapPtr(T *ptr) : ptr_(ptr) {}

        T *get() const { return ptr_; }
        T *extract() const { return ptr_; }

        explicit operator bool() const { return ptr_ != nullptr; }
        bool operator==(std::nullptr_t) const { return ptr_ == nullptr; }
        bool operator!=(std::nullptr_t) const { return ptr_ != nullptr; }

    private:
        T *ptr_;
    };

    static_assert(sizeof(HeapPtr<HeapObject>) == sizeof(HeapObject *));

    template <typename T> class OwnedHeapPtr
    {
    public:
        OwnedHeapPtr() : ptr_(nullptr) {}
        OwnedHeapPtr(std::nullptr_t) : ptr_(nullptr) {}
        explicit OwnedHeapPtr(T *ptr) : ptr_(ptr) {}
        explicit OwnedHeapPtr(HeapPtr<T> ptr) : OwnedHeapPtr(ptr.get()) {}

        OwnedHeapPtr &operator=(T *ptr)
        {
            ptr_ = ptr;
            return *this;
        }
        OwnedHeapPtr &operator=(std::nullptr_t)
        {
            ptr_ = nullptr;
            return *this;
        }
        OwnedHeapPtr &operator=(HeapPtr<T> ptr) { return *this = ptr.get(); }

        T *get() const { return ptr_; }
        T *extract() const { return ptr_; }
        T *operator->() const { return ptr_; }
        explicit operator bool() const { return ptr_ != nullptr; }
        operator HeapPtr<T>() const { return HeapPtr<T>(ptr_); }
        bool operator==(std::nullptr_t) const { return ptr_ == nullptr; }
        bool operator!=(std::nullptr_t) const { return ptr_ != nullptr; }

    private:
        T *ptr_;
    };

    template <typename T> class MemberHeapPtr
    {
    public:
        // TODO(write-barrier): Remember old owners receiving young pointers
        // through initialization, copy assignment or a direct store.
        MemberHeapPtr() : ptr_(nullptr) {}
        MemberHeapPtr(std::nullptr_t) : ptr_(nullptr) {}
        explicit MemberHeapPtr(T *ptr) : ptr_(ptr) {}
        explicit MemberHeapPtr(HeapPtr<T> ptr) : MemberHeapPtr(ptr.get()) {}

        MemberHeapPtr &operator=(T *ptr)
        {
            ptr_ = ptr;
            return *this;
        }
        MemberHeapPtr &operator=(std::nullptr_t)
        {
            ptr_ = nullptr;
            return *this;
        }
        MemberHeapPtr &operator=(HeapPtr<T> ptr) { return *this = ptr.get(); }

        T *get() const { return ptr_; }
        T *extract() const { return ptr_; }
        T *operator->() const { return ptr_; }
        explicit operator bool() const { return ptr_ != nullptr; }
        operator HeapPtr<T>() const { return HeapPtr<T>(ptr_); }
        bool operator==(std::nullptr_t) const { return ptr_ == nullptr; }
        bool operator!=(std::nullptr_t) const { return ptr_ != nullptr; }

    private:
        T *ptr_;
    };

    static_assert(sizeof(OwnedHeapPtr<HeapObject>) == sizeof(HeapObject *));
    static_assert(sizeof(MemberHeapPtr<HeapObject>) == sizeof(HeapObject *));

}  // namespace cl

#endif  // CL_HEAP_PTR_H
