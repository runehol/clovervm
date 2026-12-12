#include "memory/slab_pool.h"

#include <algorithm>
#include <cassert>

namespace cl
{
    SlabAllocator *SlabPool::acquire_slab(size_t mapping_size)
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        if(mapping_size == slab_size)
        {
            if(SlabAllocator *cached_slab = try_take_cached_empty_slab_locked())
            {
                assert(!cached_slab->is_initialized());
                return cached_slab;
            }
        }

        return slabs
            .emplace_front(std::make_unique<SlabAllocator>(mapping_size))
            .get();
    }

    void SlabPool::erase_slab_locked(SlabAllocator *slab)
    {
        auto it = std::find_if(
            slabs.begin(), slabs.end(),
            [slab](const std::unique_ptr<SlabAllocator> &owned_slab) {
                return owned_slab.get() == slab;
            });
        assert(it != slabs.end());
        slabs.erase(it);
    }

    void SlabPool::cache_empty_slab_locked(SlabAllocator *slab)
    {
        assert(slab != nullptr);
        assert(slab->size() == slab_size);
        empty_slab_cache.push_back(slab);
        if(empty_slab_cache.size() > EmptySlabCacheCapacity)
        {
            SlabAllocator *oldest = empty_slab_cache.front();
            empty_slab_cache.pop_front();
            erase_slab_locked(oldest);
        }
    }

    SlabAllocator *SlabPool::try_take_cached_empty_slab_locked()
    {
        if(empty_slab_cache.empty())
        {
            return nullptr;
        }

        SlabAllocator *slab = empty_slab_cache.back();
        empty_slab_cache.pop_back();
        return slab;
    }

    void SlabPool::return_empty_slab(SlabAllocator *slab)
    {
        assert(slab != nullptr);
        assert(!slab->is_participating_in_collection());
        assert(!slab->is_initialized());
        const std::lock_guard<std::mutex> lock(pool_mutex);
        if(slab->size() == slab_size)
        {
            cache_empty_slab_locked(slab);
            return;
        }

        erase_slab_locked(slab);
    }

    uint64_t SlabPool::count_valid_objects_in_tracked_bump_slabs_slow() const
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        uint64_t total = 0;
        for(const std::unique_ptr<SlabAllocator> &slab: slabs)
        {
            total += slab->count_valid_objects_if_tracked_bump_slow();
        }
        return total;
    }

    bool
    SlabPool::contains_active_address_for_testing(const void *address) const
    {
        const uintptr_t target = reinterpret_cast<uintptr_t>(address);
        const std::lock_guard<std::mutex> lock(pool_mutex);
        for(const auto &slab: slabs)
        {
            if(slab->is_initialized() &&
               target >= reinterpret_cast<uintptr_t>(slab->start()) &&
               target < reinterpret_cast<uintptr_t>(slab->end()))
            {
                return true;
            }
        }
        return false;
    }

    size_t SlabPool::empty_slab_cache_size_for_testing() const
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        return empty_slab_cache.size();
    }

}  // namespace cl
