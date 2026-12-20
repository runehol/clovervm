#include "memory/bump_heap.h"

#include "memory/allocation_pressure.h"
#include "memory/slab_pool.h"
#include "object_model/value_tags.h"
#include "runtime/fatal.h"

#include <cassert>
#include <cstdint>
#include <utility>

namespace cl
{
    BumpHeap::BumpHeap(SlabPool &pool, size_t allocation_offset,
                       AllocationPressure *pressure)
        : pool(&pool), allocation_offset(allocation_offset), pressure(pressure),
          current_slab(initialize_slab(pool.acquire_slab(), pressure))
    {
    }

    BumpHeap::~BumpHeap() { release_slabs(); }

    BumpHeap::BumpHeap(BumpHeap &&other) noexcept { take_state(other); }

    BumpHeap &BumpHeap::operator=(BumpHeap &&other) noexcept
    {
        if(this != &other)
        {
            release_slabs();
            take_state(other);
        }
        return *this;
    }

    void BumpHeap::take_state(BumpHeap &other) noexcept
    {
        assert(slabs.empty());
        pool = std::exchange(other.pool, nullptr);
        allocation_offset = std::exchange(other.allocation_offset, 0);
        pressure = std::exchange(other.pressure, nullptr);
        slabs.swap(other.slabs);
        ordinary_slab_count_ = std::exchange(other.ordinary_slab_count_, 0);
        current_slab = std::exchange(other.current_slab, nullptr);
        bytes_reserved_outside_current_slab =
            std::exchange(other.bytes_reserved_outside_current_slab, 0);
    }

    void BumpHeap::release_slabs() noexcept { clear_slabs(nullptr); }

    void BumpHeap::clear_slabs(SlabAllocator *retain) noexcept
    {
        for(SlabAllocator *slab: slabs)
        {
            slab->bump_deinitialize();
            if(slab != retain)
                pool->return_empty_slab(slab);
        }
        slabs.clear();
        ordinary_slab_count_ = 0;
        current_slab = nullptr;
        bytes_reserved_outside_current_slab = 0;
    }

    void BumpHeap::reset_after_collection()
    {
        assert(pool && current_slab);
        // Dedicated mappings never replace the ordinary allocation cursor.
        SlabAllocator *cursor = current_slab;
        clear_slabs(cursor);
        current_slab = initialize_slab(cursor, nullptr);
    }

    void BumpHeap::visit_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor)
    {
        for(SlabAllocator *slab: slabs)
        {
            visitor(*slab);
        }
    }

    SlabAllocator *BumpHeap::initialize_slab(SlabAllocator *slab,
                                             AllocationPressure *charge)
    {
        slab->initialize(SlabMode::Bump, allocation_offset);
        slabs.push_back(slab);
        if(pool->is_ordinary_slab_size(slab->size()))
            ++ordinary_slab_count_;
        if(charge != nullptr)
            charge->account(slab->size());
        return slab;
    }

    char *BumpHeap::allocate_slow(size_t n_bytes)
    {
        SlabAllocator *slab;
        if(n_bytes >= LargeAllocationSize)
        {
            size_t padding =
                (size_t(0) - n_bytes) & (value_ptr_granularity - 1);
            size_t aligned_size = n_bytes + padding;
            if(unlikely(aligned_size < n_bytes ||
                        aligned_size > SIZE_MAX - allocation_offset))
            {
                fatal("large allocation size overflow");
            }

            slab = initialize_slab(
                pool->acquire_slab(allocation_offset + aligned_size), pressure);
            bytes_reserved_outside_current_slab += aligned_size;
        }
        else
        {
            bytes_reserved_outside_current_slab +=
                current_slab->bump_bytes_reserved();
            current_slab = initialize_slab(pool->acquire_slab(), pressure);
            slab = current_slab;
        }

        char *memory = slab->bump_allocate(n_bytes);
        assert(memory != nullptr);
        return memory;
    }
}  // namespace cl
