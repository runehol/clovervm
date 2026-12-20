#include "memory/slab_pool.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace cl
{
    SlabAllocator *SlabPool::acquire_slab(size_t mapping_size)
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        if(is_ordinary_slab_size(mapping_size))
        {
            if(SlabAllocator *cached_slab = try_take_cached_empty_slab_locked())
            {
                assert(!cached_slab->is_initialized());
                return cached_slab;
            }
        }

        auto owned = std::make_unique<SlabAllocator>(mapping_size);
        auto *slab = owned.get();
        slabs.emplace(slab, std::move(owned));
        return slab;
    }

    void SlabPool::erase_slab_locked(SlabAllocator *slab)
    {
        [[maybe_unused]] size_t erased = slabs.erase(slab);
        assert(erased == 1);
    }

    void SlabPool::set_full_collection_cache_target(size_t slab_count)
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        cache_capacity = std::max(MinimumCacheCapacity, slab_count);
        trim_cache_locked();
    }

    void SlabPool::cache_empty_slab_locked(SlabAllocator *slab)
    {
        assert(slab != nullptr);
        assert(is_ordinary_slab_size(slab->size()));
        empty_slab_cache.push_back(slab);
        trim_cache_locked();
    }

    void SlabPool::trim_cache_locked()
    {
        while(empty_slab_cache.size() > cache_capacity)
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
        if(is_ordinary_slab_size(slab->size()))
        {
            cache_empty_slab_locked(slab);
            return;
        }

        erase_slab_locked(slab);
    }

    size_t SlabPool::stable_allocated_slots_for_testing() const
    {
        const std::lock_guard<std::mutex> lock(pool_mutex);
        size_t total = 0;
        for(const auto &[slab, owner]: slabs)
        {
            total += slab->stable_allocated_slots_for_testing();
        }
        return total;
    }

    bool
    SlabPool::contains_active_address_for_testing(const void *address) const
    {
        const uintptr_t target = reinterpret_cast<uintptr_t>(address);
        const std::lock_guard<std::mutex> lock(pool_mutex);
        for(const auto &[slab, owner]: slabs)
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
