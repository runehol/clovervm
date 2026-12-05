#include "memory/global_heap.h"

#include "memory/thread_local_heap.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <cassert>

namespace cl
{
    namespace
    {
        [[noreturn]] NOINLINE void
        abort_missing_slab_for_address(const void *ptr)
        {
            (void)ptr;
            fatal("missing slab for heap address");
        }
    }  // namespace

    GlobalHeap::GlobalHeap(size_t _offset, size_t _slab_size)
        : offset(_offset), slab_size(_slab_size)
    {
        assert(offset < value_ptr_granularity);
    }

    SlabAllocator *GlobalHeap::make_new_slab()
    {
        return make_new_slab(slab_size);
    }

    SlabAllocator *GlobalHeap::make_new_slab(size_t actual_slab_size)
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        if(actual_slab_size == slab_size)
        {
            SlabAllocator *cached_slab = try_take_cached_empty_slab_locked();
            if(cached_slab != nullptr)
            {
                slab_registry.register_slab(*cached_slab);
                return cached_slab;
            }
        }

        SlabAllocator *slab =
            slabs
                .emplace_front(
                    std::make_unique<SlabAllocator>(offset, actual_slab_size))
                .get();
        slab_registry.register_slab(*slab);
        return slab;
    }

    SlabAllocator *GlobalHeap::slab_for_address_unlocked(const void *ptr) const
    {
        SlabAllocator *slab = slab_registry.find_slab_unlocked(ptr);
        if(unlikely(slab == nullptr))
        {
            assert(false &&
                   "address is not covered by this heap's slab lookup");
            abort_missing_slab_for_address(ptr);
        }
        return slab;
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
        slab->reset();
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

    bool GlobalHeap::release_slab_if_empty(SlabAllocator *slab)
    {
        assert(slab != nullptr);
        const std::lock_guard<std::mutex> lock(heap_mutex);
        if(slab->has_reclaim_blockers())
        {
            return false;
        }

        slab_registry.unregister_slab(*slab);
        if(slab->size() == slab_size)
        {
            cache_empty_slab_locked(slab);
            return true;
        }

        erase_slab_locked(slab);
        return true;
    }

    HeapAllocation GlobalHeap::allocate_large_object(size_t n_bytes)
    {
        size_t padding = (size_t(0) - n_bytes) & (value_ptr_granularity - 1);
        size_t aligned_size = n_bytes + padding;
        if(unlikely(aligned_size < n_bytes || aligned_size > SIZE_MAX - offset))
        {
            fatal("large allocation size overflow");
        }
        size_t required_slab_size = offset + aligned_size;
        SlabAllocator *single_allocator = make_new_slab(required_slab_size);
        char *memory = single_allocator->allocate(n_bytes);
        assert(memory != nullptr);
        return {memory, single_allocator};
    }

    HeapAllocation GlobalHeap::allocate_global(size_t n_bytes)
    {
        const std::lock_guard<std::mutex> lock(global_allocator_mutex);
        if(global_allocator == nullptr)
            global_allocator = std::make_unique<ThreadLocalHeap>(this);
        return global_allocator->allocate(n_bytes);
    }

    void GlobalHeap::mark_valid_object(HeapObject *obj)
    {
        slab_for_object_unlocked(obj)->mark_valid_object(obj);
    }

    uint64_t GlobalHeap::total_reclaim_blockers_for_testing() const
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        uint64_t total = 0;
        for(const std::unique_ptr<SlabAllocator> &slab: slabs)
        {
            total += slab->count_reclaim_blockers_slow();
        }
        return total;
    }

    uint64_t GlobalHeap::count_valid_objects_slow() const
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        uint64_t total = 0;
        for(const std::unique_ptr<SlabAllocator> &slab: slabs)
        {
            total += slab->count_valid_objects_slow();
        }
        return total;
    }

    bool GlobalHeap::has_slab_for_address_for_testing(const void *ptr) const
    {
        return slab_registry.contains_address(ptr);
    }

    size_t GlobalHeap::empty_slab_cache_size_for_testing() const
    {
        const std::lock_guard<std::mutex> lock(heap_mutex);
        return empty_slab_cache.size();
    }

    GlobalHeap::~GlobalHeap() = default;
}  // namespace cl
