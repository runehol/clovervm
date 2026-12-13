#ifndef CL_STABLE_HEAP_H
#define CL_STABLE_HEAP_H

#include "memory/heap_constants.h"
#include "memory/stable_size_class.h"
#include "object_model/value_tags.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <vector>

namespace cl
{
    // Borrows a default-sized slab pool. The caller serializes access and
    // completes a final sweep that retires all slots before destruction.
    class StableHeap
    {
    public:
        explicit StableHeap(SlabPool &pool,
                            AllocationPressure *pressure = nullptr);
        ~StableHeap();

        StableHeap(const StableHeap &) = delete;
        StableHeap &operator=(const StableHeap &) = delete;

        // The extent is positive and includes the object header.
        char *allocate(size_t allocated_bytes)
        {
            assert(allocated_bytes != 0);
            if(unlikely(allocated_bytes > MaxStride))
            {
                return allocate_oversized(allocated_bytes);
            }
            size_t extent = std::max(allocated_bytes, MinStride);
            size_t index = std::bit_width(extent - 1) - MinStrideShift;
            return classes[index].allocate();
        }

        void visit_slabs(
            absl::FunctionRef<void(const SlabAllocator &)> visitor) const;
        void
        visit_mutable_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor);
        // Publish participating slabs after all dead slots have been retired.
        void apply_sweep();

    private:
        static constexpr size_t MinStride = value_ptr_granularity;
        static constexpr size_t MaxStride = 16 * 1024;
        static constexpr int MinStrideShift = std::countr_zero(MinStride);
        static constexpr size_t ClassCount =
            std::bit_width(MaxStride) - MinStrideShift;
        static_assert(std::has_single_bit(MinStride));
        static_assert(std::has_single_bit(MaxStride));
        static_assert(SlabLookupGranuleSize <= MaxStride);

        NOINLINE char *allocate_oversized(size_t allocated_bytes);

        SlabPool &pool;
        AllocationPressure *pressure;
        std::array<StableSizeClass, ClassCount> classes;
        std::vector<SlabAllocator *> oversized_slabs;
    };
}  // namespace cl

#endif  // CL_STABLE_HEAP_H
