#ifndef CL_ROOT_H
#define CL_ROOT_H

#include "memory/gc_config.h"
#include "memory/scoped_root.h"
#include "object_model/owned.h"

#include <cstddef>

namespace cl
{
    // Stack locals only. Destroy in reverse construction order while the
    // thread is alive. Reload through the root after a safepoint.
    template <typename T> class Root
    {
    public:
        explicit Root(T value) : Root(*active_thread(), value) {}

        Root(const Root &) = delete;
        Root(Root &&) = delete;
        Root &operator=(const Root &) = delete;
        Root &operator=(Root &&) = delete;
        void *operator new(size_t) = delete;
        void *operator new[](size_t) = delete;

#if CLOVER_USE_TRACING_GC
        Root(ThreadState &thread, T value)
            : slot_(value.raw_value()),
              registration_(thread, HeapReferenceSlot(&slot_))
        {
        }

        Root &operator=(T value)
        {
            slot_ = value.raw_value();
            return *this;
        }

        Value raw_value() const { return slot_; }
#else
        Root(ThreadState &, T value) : owner_(value) {}

        Root &operator=(T value)
        {
            owner_ = value;
            return *this;
        }

        Value raw_value() const { return owner_.raw_value(); }
#endif

        T value() const { return T::from_value_unchecked(raw_value()); }

        decltype(auto) extract() const
        requires requires(const T &value) { value.extract(); }
        {
            return value().extract();
        }

    private:
#if CLOVER_USE_TRACING_GC
        Value slot_;
        ScopedRoot registration_;
#else
        Owned<T> owner_;
#endif
    };
}  // namespace cl

#endif  // CL_ROOT_H
