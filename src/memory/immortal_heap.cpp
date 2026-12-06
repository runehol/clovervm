#include "memory/immortal_heap.h"

#include "memory/slab_pool.h"
#include "object_model/value_tags.h"
#include "runtime/fatal.h"

#include <cassert>
#include <cstdint>

namespace cl
{
    ImmortalHeap::ImmortalHeap(SlabPool &pool)
        : pool(pool), current_slab(initialize_slab(pool.acquire_slab()))
    {
    }

    SlabAllocator *ImmortalHeap::initialize_slab(SlabAllocator *slab)
    {
        slab->initialize(SlabMode::Bump, value_interned_ptr_tag);
        return slab;
    }

    HeapAllocation ImmortalHeap::allocate_slow(size_t n_bytes)
    {
        SlabAllocator *slab;
        if(n_bytes >= LargeAllocationSize)
        {
            size_t padding =
                (size_t(0) - n_bytes) & (value_ptr_granularity - 1);
            size_t aligned_size = n_bytes + padding;
            if(unlikely(aligned_size < n_bytes ||
                        aligned_size > SIZE_MAX - value_interned_ptr_tag))
            {
                fatal("large allocation size overflow");
            }

            slab = initialize_slab(
                pool.acquire_slab(value_interned_ptr_tag + aligned_size));
            bytes_reserved_outside_current_slab += aligned_size;
        }
        else
        {
            bytes_reserved_outside_current_slab +=
                current_slab->bump_bytes_reserved();
            current_slab = initialize_slab(pool.acquire_slab());
            slab = current_slab;
        }

        char *memory = slab->bump_allocate(n_bytes);
        assert(memory != nullptr);
        return {memory, slab};
    }
}  // namespace cl
