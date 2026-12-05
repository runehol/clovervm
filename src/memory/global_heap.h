#ifndef CL_GLOBAL_HEAP_H
#define CL_GLOBAL_HEAP_H

#include "memory/heap_constants.h"
#include "memory/heap_construction.h"
#include "memory/slab_allocator.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>

namespace cl
{
    class SlabAddressRegistry;
    class ThreadLocalHeap;

    /* global heap, shared between threads */

    class GlobalHeap
    {
    public:
        GlobalHeap(SlabAddressRegistry *_slab_registry, size_t _offset,
                   size_t _slab_size);
        // Destruction can leave entries for unmapped slabs. Registry lookups
        // and new registrations must have stopped before the heap shuts down.
        ~GlobalHeap();

        static GlobalHeap refcounted_heap(SlabAddressRegistry *registry,
                                          size_t slab_size = DefaultSlabSize)
        {
            return GlobalHeap(registry, value_refcounted_ptr_tag, slab_size);
        }

        static GlobalHeap interned_heap(SlabAddressRegistry *registry,
                                        size_t slab_size = DefaultSlabSize)
        {
            return GlobalHeap(registry, value_interned_ptr_tag, slab_size);
        }

        HeapAllocation allocate(size_t n_bytes)
        {
            return allocate_global(n_bytes);
        }
        HeapAllocation allocate_global(size_t n_bytes);
        InitialMobilityPolicy initial_mobility_policy() const
        {
            return offset == value_interned_ptr_tag
                       ? InitialMobilityPolicy::NonMoving
                       : InitialMobilityPolicy::Movable;
        }
        template <typename T, InitialMobilityPolicy policy, typename... Args>
        T *make_global_internal_raw(Args &&...args)
        {
            static_assert(std::is_base_of_v<HeapObject, T>);
            static_assert(HasNativeObjectSize<T>::value);
            assert(policy == initial_mobility_policy());
            return construct_object<T, policy>(this,
                                               std::forward<Args>(args)...);
        }

        template <typename T, InitialMobilityPolicy policy, typename... Args>
        TValue<T> make_global_internal_value(Args &&...args)
        {
            return TValue<T>::from_oop(make_global_internal_raw<T, policy>(
                std::forward<Args>(args)...));
        }

        size_t slab_offset() const { return offset; }
        SlabAllocator *acquire_slab() { return acquire_slab(slab_size); }
        SlabAllocator *acquire_slab(size_t mapping_size);

        // The caller unregisters and deinitializes the empty slab before
        // return.
        void return_empty_slab(SlabAllocator *slab);

        // Call with allocation and reclamation quiescent. heap_mutex protects
        // the mapping list, while slab bitmaps are updated outside that lock.
        uint64_t count_valid_objects_slow() const;
        size_t empty_slab_cache_size_for_testing() const;

    private:
        static constexpr size_t EmptySlabCacheCapacity = 10;

        void erase_slab_locked(SlabAllocator *slab);
        void cache_empty_slab_locked(SlabAllocator *slab);
        SlabAllocator *try_take_cached_empty_slab_locked();

        mutable std::mutex heap_mutex;
        std::deque<std::unique_ptr<SlabAllocator>> slabs;
        std::deque<SlabAllocator *> empty_slab_cache;
        SlabAddressRegistry *slab_registry;
        size_t offset;
        size_t slab_size;
        std::unique_ptr<ThreadLocalHeap> global_allocator;
        std::mutex global_allocator_mutex;
    };
}  // namespace cl

#endif  // CL_GLOBAL_HEAP_H
