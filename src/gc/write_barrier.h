#ifndef CL_WRITE_BARRIER_H
#define CL_WRITE_BARRIER_H

#include "object_model/heap_object.h"
#include "object_model/member.h"

#include <concepts>
#include <type_traits>

namespace cl
{
    class ThreadState;

    enum class BarrierStrategy
    {
        OwnerFirst,
        ChildFirst,
        OwnerOnly
    };

    // Until minor collections are enabled, checks are intentionally empty.
    // Keep the checked child and the stored value identical.
    inline void ensure_write_barrier(ThreadState *, HeapObject *) {}

    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
              IsValueLikeConcept T>
    inline void ensure_write_barrier(ThreadState *, HeapObject *, T)
    {
    }

    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst>
    inline void ensure_write_barrier(ThreadState *, HeapObject *, HeapObject *)
    {
    }

    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
              std::derived_from<HeapObject> Owner, IsValueLikeConcept T>
    inline void
    barrier_store(ThreadState *thread, std::type_identity_t<Owner> *owner,
                  Member<T> Owner::*field, std::type_identity_t<T> value)
    {
        ensure_write_barrier<strategy>(thread, owner, value);
        owner->*field = value;
    }

    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
              std::derived_from<HeapObject> Owner,
              std::derived_from<HeapObject> T>
    inline void barrier_store(ThreadState *thread,
                              std::type_identity_t<Owner> *owner,
                              MemberHeapPtr<T> Owner::*field,
                              std::type_identity_t<T *> value)
    {
        ensure_write_barrier<strategy>(thread, owner, value);
        owner->*field = value;
    }
}  // namespace cl

#endif
