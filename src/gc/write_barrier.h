#ifndef CL_WRITE_BARRIER_H
#define CL_WRITE_BARRIER_H

#include "build_config.h"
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

    namespace barrier_detail
    {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        void remember(ThreadState *thread, HeapObject *owner) noexcept;

        inline bool is_young_child(HeapObject *child)
        {
            return child && is_young(child->normal_generation_state());
        }

        template <IsValueLikeConcept T> inline bool is_young_child(T child)
        {
            Value value = child.raw_value();
            return value.is_collectible_ptr() && is_young_child(value.as.ptr);
        }
#endif

        template <BarrierStrategy strategy, class Child>
        [[nodiscard]] inline bool needs_barrier(HeapObject *owner, Child child)
        {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
            if constexpr(strategy == BarrierStrategy::ChildFirst)
            {
                if(!is_young_child(child))
                    return false;
            }
            if(!is_unremembered_old(owner->normal_generation_state()))
                return false;
            if constexpr(strategy == BarrierStrategy::OwnerFirst)
                return is_young_child(child);
            return true;
#else
            return false;
#endif
        }

        template <BarrierStrategy strategy, class Child>
        inline void check_store(ThreadState *thread, HeapObject *owner,
                                Child child)
        {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
            if(needs_barrier<strategy>(owner, child))
                remember(thread, owner);
#endif
        }
    }  // namespace barrier_detail

    // A false result covers only this owner and child, until the next
    // safepoint. Check the tag before touching the owner's header.
    [[nodiscard]] inline bool needs_write_barrier(HeapObject *owner,
                                                  Value child)
    {
        return barrier_detail::needs_barrier<BarrierStrategy::ChildFirst>(
            owner, child);
    }

    // No safepoint or re-entry between this check and the protected store.
    inline void ensure_write_barrier(ThreadState *thread, HeapObject *owner)
    {
        barrier_detail::check_store<BarrierStrategy::OwnerOnly>(thread, owner,
                                                                nullptr);
    }

    template <BarrierStrategy strategy, IsValueLikeConcept T>
    inline void ensure_write_barrier(ThreadState *thread, HeapObject *owner,
                                     T child)
    {
        barrier_detail::check_store<strategy>(thread, owner, child);
    }

    template <BarrierStrategy strategy>
    inline void ensure_write_barrier(ThreadState *thread, HeapObject *owner,
                                     HeapObject *child)
    {
        barrier_detail::check_store<strategy>(thread, owner, child);
    }

    template <BarrierStrategy strategy, std::derived_from<HeapObject> Owner,
              IsValueLikeConcept T>
    inline void
    barrier_store(ThreadState *thread, std::type_identity_t<Owner> *owner,
                  Member<T> Owner::*field, std::type_identity_t<T> value)
    {
        ensure_write_barrier<strategy>(thread, owner, value);
        owner->*field = value;
    }

    template <BarrierStrategy strategy, std::derived_from<HeapObject> Owner,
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
    template <BarrierStrategy strategy, class Embedded, IsValueLikeConcept T>
    inline void barrier_store(ThreadState *thread, HeapObject *owner,
                              Embedded *embedded, Member<T> Embedded::*field,
                              std::type_identity_t<T> value)
    {
        assert(is_embedded_in(owner, embedded));
        ensure_write_barrier<strategy>(thread, owner, value);
        embedded->*field = value;
    }

    template <BarrierStrategy strategy, class Embedded,
              std::derived_from<HeapObject> T>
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
