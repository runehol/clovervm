#ifndef CL_SLAB_POOL_H
#define CL_SLAB_POOL_H

#include "memory/heap_constants.h"
#include "memory/slab_allocator.h"
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>

namespace cl
{
    // Owns slab mappings and caches empty slabs for reuse.
    class SlabPool
    {
    public:
        explicit SlabPool(size_t slab_size = DefaultSlabSize)
            : slab_size(slab_size)
        {
        }

        // Destruction can leave entries for unmapped slabs. Registry lookups
        // and new registrations must have stopped before the heap shuts down.
        ~SlabPool() = default;

        SlabAllocator *acquire_slab() { return acquire_slab(slab_size); }
        SlabAllocator *acquire_slab(size_t mapping_size);

        // The caller unregisters and deinitializes the empty slab before
        // return.
        void return_empty_slab(SlabAllocator *slab);

        // Call only for a tracked-bump pool with allocation and reclamation
        // quiescent. pool_mutex protects the mapping list, while slab bitmaps
        // are updated outside that lock.
        uint64_t count_valid_objects_slow() const;
        size_t empty_slab_cache_size_for_testing() const;

    private:
        static constexpr size_t EmptySlabCacheCapacity = 10;

        void erase_slab_locked(SlabAllocator *slab);
        void cache_empty_slab_locked(SlabAllocator *slab);
        SlabAllocator *try_take_cached_empty_slab_locked();

        mutable std::mutex pool_mutex;
        std::deque<std::unique_ptr<SlabAllocator>> slabs;
        std::deque<SlabAllocator *> empty_slab_cache;
        size_t slab_size;
    };
}  // namespace cl

#endif  // CL_SLAB_POOL_H
