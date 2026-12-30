#include "memory/stable_size_class.h"

#include "memory/allocation_pressure.h"
#include "memory/slab_pool.h"
#include "object_model/value_tags.h"

#include <cassert>

namespace cl
{
    StableSizeClass::StableSizeClass(SlabPool &pool, size_t stride,
                                     AllocationPressure *pressure,
                                     size_t offset)
        : pool(pool), pressure(pressure), stride(stride), offset(offset)
    {
        assert(stride != 0 && stride % value_ptr_granularity == 0);
    }

    StableSizeClass::~StableSizeClass() { assert(slabs.empty()); }

    char *StableSizeClass::allocate_slow()
    {
        if(available_slabs.empty())
        {
            SlabAllocator *slab = pool.acquire_slab();
            slab->initialize_stable(offset, stride);
            slabs.push_back(slab);
            current_slab = slab;
            if(pressure)
                pressure->account(slab->size());
        }
        else
        {
            current_slab = available_slabs.back();
            available_slabs.pop_back();
        }
        char *slot = current_slab->stable_allocate();
        assert(slot != nullptr);
        return slot;
    }

    void StableSizeClass::visit_slabs(
        absl::FunctionRef<void(const SlabAllocator &)> visitor) const
    {
        for(const SlabAllocator *slab: slabs)
        {
            visitor(*slab);
        }
    }

    void StableSizeClass::visit_mutable_slabs(
        absl::FunctionRef<void(SlabAllocator &)> visitor)
    {
        for(SlabAllocator *slab: slabs)
        {
            visitor(*slab);
        }
    }

    uint64_t StableSizeClass::apply_sweep()
    {
        uint64_t retired_bytes = 0;
        available_slabs.reserve(slabs.size());
        available_slabs.clear();
        // A slab acquired during tracing still has its original cursor.
        // All other new slabs filled before we switched away from them.
        if(current_slab && current_slab->is_participating_in_collection())
        {
            current_slab = nullptr;
        }
        std::erase_if(slabs, [&](SlabAllocator *slab) {
            if(!slab->is_participating_in_collection())
            {
                return false;
            }
            auto [occupancy, retired] = slab->stable_apply_sweep();
            retired_bytes += retired;
            if(occupancy == StableSlabOccupancy::Partial)
            {
                available_slabs.push_back(slab);
            }
            if(occupancy == StableSlabOccupancy::Empty)
            {
                slab->stable_deinitialize();
                pool.return_empty_slab(slab);
                return true;
            }
            return false;
        });
        return retired_bytes;
    }
}  // namespace cl
