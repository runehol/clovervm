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
#include <cstdint>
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

        // Count occupied strides, including slots reused after a sweep.
        uint64_t allocated_bytes() const { return allocated_bytes_; }
        uint64_t bytes_used() const
        {
            return allocated_bytes_ - retired_bytes_;
        }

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
            char *slot = classes[index].allocate();
            allocated_bytes_ += MinStride << index;
            return slot;
        }

        char *allocate_value_identity(size_t bytes)
        {
            // The only admitted value-identity layout is one granule.
            assert(bytes == MinStride);
            allocated_bytes_ += bytes;
            return values.allocate();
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

        uint64_t allocated_bytes_ = 0;
        uint64_t retired_bytes_ = 0;
        SlabPool &pool;
        AllocationPressure *pressure;
        StableSizeClass values;
        std::array<StableSizeClass, ClassCount> classes;
        std::vector<SlabAllocator *> oversized_slabs;
    };
}  // namespace cl

#endif  // CL_STABLE_HEAP_H
