#ifndef CL_ROOT_H
#define CL_ROOT_H

#include "memory/scoped_root.h"

#include <cstddef>

namespace cl
{
    // Stack locals only. The thread must be non-null and outlive the root.
    // Destroy in reverse construction order. Reload through the root after a
    // safepoint.
    template <typename T> class Root
    {
    public:
        Root(const Root &) = delete;
        Root(Root &&) = delete;
        Root &operator=(const Root &) = delete;
        Root &operator=(Root &&) = delete;
        void *operator new(size_t) = delete;
        void *operator new[](size_t) = delete;

        Root(ThreadState *thread, T value)
            : slot_(value.raw_value()),
              registration_(*thread, HeapReferenceSlot(&slot_))
        {
        }

        Root &operator=(T value)
        {
            slot_ = value.raw_value();
            return *this;
        }

        Value raw_value() const { return slot_; }

        T value() const { return T::from_value_unchecked(raw_value()); }

        decltype(auto) extract() const
        requires requires(const T &value) { value.extract(); }
        {
            return value().extract();
        }

    private:
        Value slot_;
        ScopedRoot registration_;
    };

    template <typename T = Value> using StackRoot = Root<T>;
}  // namespace cl

#endif  // CL_ROOT_H
