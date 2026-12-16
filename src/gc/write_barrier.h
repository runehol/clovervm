#ifndef CL_WRITE_BARRIER_H
#define CL_WRITE_BARRIER_H

#include "object_model/heap_object.h"
#include "object_model/member.h"

#include <cassert>
#include <concepts>
#include <cstddef>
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

#ifndef NDEBUG
    namespace barrier_detail
    {
        bool contains(const HeapObject *owner, const void *member, size_t size);
    }

    template <class Embedded>
    bool is_embedded_in(const HeapObject *owner, const Embedded *embedded)
    {
        return barrier_detail::contains(owner, embedded, sizeof(Embedded));
    }
#endif

    // The containing heap object owns the slot. The embedded member supplies
    // its address without keeping a back pointer to the owner.
    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
              class Embedded, IsValueLikeConcept T>
    inline void barrier_store(ThreadState *thread, HeapObject *owner,
                              Embedded *embedded, Member<T> Embedded::*field,
                              std::type_identity_t<T> value)
    {
        assert(is_embedded_in(owner, embedded));
        ensure_write_barrier<strategy>(thread, owner, value);
        embedded->*field = value;
    }

    template <BarrierStrategy strategy = BarrierStrategy::OwnerFirst,
              class Embedded, std::derived_from<HeapObject> T>
    inline void barrier_store(ThreadState *thread, HeapObject *owner,
                              Embedded *embedded,
                              MemberHeapPtr<T> Embedded::*field,
                              std::type_identity_t<T *> value)
    {
        assert(is_embedded_in(owner, embedded));
        ensure_write_barrier<strategy>(thread, owner, value);
        embedded->*field = value;
    }
}  // namespace cl

#endif
