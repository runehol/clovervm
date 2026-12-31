#include "memory/stable_heap.h"

#include "memory/allocation_pressure.h"
#include "memory/slab_pool.h"
#include "runtime/fatal.h"

#include <utility>

namespace cl
{
    namespace
    {
        size_t checked_add(size_t size, size_t extra)
        {
            size_t result;
            if(__builtin_add_overflow(size, extra, &result))
            {
                fatal("oversized stable allocation size overflow");
            }
            return result;
        }

        size_t checked_round_up(size_t size, size_t alignment)
        {
            size_t padding = (size_t{0} - size) & (alignment - 1);
            return checked_add(size, padding);
        }
    }  // namespace

    StableHeap::StableHeap(SlabPool &pool, AllocationPressure *pressure)
        : pool(pool), pressure(pressure),
          values(pool, MinStride, pressure, value_identity_ptr_tag),
          classes([&pool,
                   pressure]<size_t... Index>(std::index_sequence<Index...>) {
              return std::array<StableSizeClass, ClassCount>{
                  StableSizeClass(pool, MinStride << Index, pressure)...};
          }(std::make_index_sequence<ClassCount>{}))
    {
    }

    StableHeap::~StableHeap() { assert(oversized_slabs.empty()); }

    char *StableHeap::allocate_oversized(size_t allocated_bytes)
    {
        size_t stride = checked_round_up(allocated_bytes, MinStride);
        size_t extent = checked_add(stride, value_collectible_ptr_tag);
        size_t mapping_size = checked_round_up(extent, SlabLookupGranuleSize);
        // Lookup-granule padding is smaller than the stride. The OS handles
        // host-page padding outside these logical slot bounds.
        SlabAllocator *slab = pool.acquire_slab(mapping_size);
        slab->initialize_stable(value_collectible_ptr_tag, stride);
        oversized_slabs.push_back(slab);
        if(pressure)
            pressure->account(slab->size());
        char *slot = slab->stable_allocate();
        assert(slot != nullptr);
        allocated_bytes_ += stride;
        return slot;
    }

    void StableHeap::visit_slabs(
        absl::FunctionRef<void(const SlabAllocator &)> visitor) const
    {
        values.visit_slabs(visitor);
        for(const StableSizeClass &size_class: classes)
        {
            size_class.visit_slabs(visitor);
        }
        for(const SlabAllocator *slab: oversized_slabs)
        {
            visitor(*slab);
        }
    }

    void StableHeap::visit_mutable_slabs(
        absl::FunctionRef<void(SlabAllocator &)> visitor)
    {
        values.visit_mutable_slabs(visitor);
        for(StableSizeClass &size_class: classes)
        {
            size_class.visit_mutable_slabs(visitor);
        }
        for(SlabAllocator *slab: oversized_slabs)
        {
            visitor(*slab);
        }
    }

    void StableHeap::apply_sweep()
    {
        for(StableSizeClass &size_class: classes)
        {
            retired_bytes_ += size_class.apply_sweep();
        }
        retired_bytes_ += values.apply_sweep();
        std::erase_if(oversized_slabs, [&](SlabAllocator *slab) {
            if(!slab->is_participating_in_collection())
            {
                return false;
            }
            auto [occupancy, retired] = slab->stable_apply_sweep();
            retired_bytes_ += retired;
            assert(occupancy != StableSlabOccupancy::Partial);
            if(occupancy == StableSlabOccupancy::Empty)
            {
                slab->stable_deinitialize();
                pool.return_empty_slab(slab);
                return true;
            }
            return false;
        });
    }
}  // namespace cl
