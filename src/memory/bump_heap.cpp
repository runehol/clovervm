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
          current_slab(pool.acquire_slab()),
          cursor_(initialize_slab(current_slab, pressure))
    {
    }

    BumpHeap::~BumpHeap() { clear_slabs(nullptr); }

    BumpHeap::BumpHeap(BumpHeap &&other) noexcept { take_state(other); }

    BumpHeap &BumpHeap::operator=(BumpHeap &&other) noexcept
    {
        if(this != &other)
        {
            clear_slabs(nullptr);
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
        accounted_bytes_ = std::exchange(other.accounted_bytes_, 0);
        cursor_ = std::move(other.cursor_);
    }

    void BumpHeap::release_slabs() noexcept { clear_slabs(nullptr); }

    void BumpHeap::clear_slabs(SlabAllocator *retain) noexcept
    {
        cursor_ = {};
        for(SlabAllocator *slab: slabs)
        {
            slab->bump_deinitialize();
            if(slab != retain)
                pool->return_empty_slab(slab);
        }
        slabs.clear();
        ordinary_slab_count_ = 0;
        current_slab = nullptr;
        accounted_bytes_ = 0;
    }

    void BumpHeap::reset_after_collection()
    {
        assert(pool && current_slab);
        // Dedicated mappings never replace the ordinary allocation cursor.
        SlabAllocator *retain = current_slab;
        clear_slabs(retain);
        current_slab = retain;
        cursor_ = initialize_slab(retain, nullptr);
    }

    void BumpHeap::visit_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor)
    {
        for(SlabAllocator *slab: slabs)
        {
            visitor(*slab);
        }
    }

    BumpCursor BumpHeap::initialize_slab(SlabAllocator *slab,
                                         AllocationPressure *charge)
    {
        BumpCursor cursor = slab->initialize_bump(allocation_offset);
        slabs.push_back(slab);
        if(pool->is_ordinary_slab_size(slab->size()))
            ++ordinary_slab_count_;
        if(charge != nullptr)
            charge->account(slab->size());
        return cursor;
    }

    char *BumpHeap::allocate_slow(size_t n_bytes)
    {
        char *memory;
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

            BumpCursor dedicated = initialize_slab(
                pool->acquire_slab(allocation_offset + aligned_size), pressure);
            accounted_bytes_ += aligned_size;
            memory = dedicated.try_allocate(n_bytes);
        }
        else
        {
            accounted_bytes_ += cursor_.bytes_from(current_slab->bump_start());
            current_slab = pool->acquire_slab();
            cursor_ = initialize_slab(current_slab, pressure);
            memory = cursor_.try_allocate(n_bytes);
        }

        assert(memory != nullptr);
        return memory;
    }
}  // namespace cl
