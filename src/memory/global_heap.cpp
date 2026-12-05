#include "memory/global_heap.h"

#include "memory/thread_local_heap.h"

#include <algorithm>
#include <cassert>

namespace cl
{
    GlobalHeap::GlobalHeap(SlabAddressRegistry *_slab_registry, size_t _offset,
                           size_t _slab_size)
        : slab_registry(_slab_registry), offset(_offset), slab_size(_slab_size)
    {
        assert(slab_registry != nullptr);
        assert(offset < value_ptr_granularity);
    }

    SlabAllocator *GlobalHeap::acquire_slab(size_t mapping_size)
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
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

    void GlobalHeap::erase_slab_locked(SlabAllocator *slab)
    {
        auto it = std::find_if(
            slabs.begin(), slabs.end(),
            [slab](const std::unique_ptr<SlabAllocator> &owned_slab) {
                return owned_slab.get() == slab;
            });
        assert(it != slabs.end());
        slabs.erase(it);
    }

    void GlobalHeap::cache_empty_slab_locked(SlabAllocator *slab)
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

    SlabAllocator *GlobalHeap::try_take_cached_empty_slab_locked()
    {
        if(empty_slab_cache.empty())
        {
            return nullptr;
        }

        SlabAllocator *slab = empty_slab_cache.back();
        empty_slab_cache.pop_back();
        return slab;
    }

    void GlobalHeap::return_empty_slab(SlabAllocator *slab)
    {
        assert(slab != nullptr);
        assert(!slab->is_initialized());
        const std::lock_guard<std::mutex> lock(heap_mutex);
        if(slab->size() == slab_size)
        {
            cache_empty_slab_locked(slab);
            return;
        }

        erase_slab_locked(slab);
    }

    HeapAllocation GlobalHeap::allocate_global(size_t n_bytes)
    {
        const std::lock_guard<std::mutex> lock(global_allocator_mutex);
        if(global_allocator == nullptr)
            global_allocator =
                std::make_unique<ThreadLocalHeap>(this, slab_registry);
        return global_allocator->allocate(n_bytes);
    }

    uint64_t GlobalHeap::count_valid_objects_slow() const
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        uint64_t total = 0;
        for(const std::unique_ptr<SlabAllocator> &slab: slabs)
        {
            if(slab->is_initialized())
                total += slab->tracked_bump_count_valid_objects_slow();
        }
        return total;
    }

    size_t GlobalHeap::empty_slab_cache_size_for_testing() const
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        return empty_slab_cache.size();
    }

    GlobalHeap::~GlobalHeap()
    {
        global_allocator.reset();
        // Slab destruction unmaps any remaining mappings. Their registry
        // entries can remain until registry destruction because lookups have
        // stopped.
    }
}  // namespace cl
