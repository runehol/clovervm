#ifndef CL_SLAB_POOL_H
#define CL_SLAB_POOL_H

#include "memory/heap_constants.h"
#include "memory/slab_allocator.h"
#include <absl/container/flat_hash_map.h>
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
        static_assert(DefaultAllocationBudget % DefaultSlabSize == 0);
        static constexpr size_t MinimumCacheCapacity =
            4 * DefaultAllocationBudget / DefaultSlabSize;

        explicit SlabPool(size_t slab_size = DefaultSlabSize)
            : slab_size(slab_size)
        {
        }

        SlabAllocator *acquire_slab() { return acquire_slab(slab_size); }
        SlabAllocator *acquire_slab(size_t mapping_size);

        bool is_ordinary_slab_size(size_t size) const
        {
            return size == slab_size;
        }

        // The caller deinitializes the empty slab before return.
        void return_empty_slab(SlabAllocator *slab);

        void set_full_collection_cache_target(size_t slab_count);

        // Call with allocation and reclamation quiescent. pool_mutex protects
        // the mapping list, while slab modes and bitmaps change outside that
        // lock.
        size_t stable_allocated_slots_for_testing() const;
        // Compare address ranges without dereferencing possibly retired
        // storage.
        bool contains_active_address_for_testing(const void *address) const;
        size_t empty_slab_cache_size_for_testing() const;

    private:
        void erase_slab_locked(SlabAllocator *slab);
        void trim_cache_locked();
        void cache_empty_slab_locked(SlabAllocator *slab);
        SlabAllocator *try_take_cached_empty_slab_locked();

        mutable std::mutex pool_mutex;
        absl::flat_hash_map<SlabAllocator *, std::unique_ptr<SlabAllocator>>
            slabs;
        std::deque<SlabAllocator *> empty_slab_cache;
        size_t slab_size;
        size_t cache_capacity = MinimumCacheCapacity;
    };
}  // namespace cl

#endif  // CL_SLAB_POOL_H
