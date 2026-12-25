#ifndef CL_JIT_ALLOCATION_PRIORITY_H
#define CL_JIT_ALLOCATION_PRIORITY_H

#include "jit/allocation/coverage.h"

#include <compare>
#include <cstdint>

namespace cl::jit::allocation
{
    enum class AllocationGroup : uint8_t
    {
        Deferred,
        Normal,
        Fixed
    };

    struct AllocationPriority
    {
        AllocationGroup group;
        Position coverage;

        friend auto operator<=>(AllocationPriority,
                                AllocationPriority) = default;
    };

    enum class EvictionRank : uint8_t
    {
        Flexible,
        UnsplittableHalfInstruction,
        UnsplittableFullInstruction,
        UnsplittableFixed
    };

    using EvictionWeight = uint64_t;

    struct EvictionPriority
    {
        EvictionRank rank;
        EvictionWeight weight;

        friend auto operator<=>(EvictionPriority, EvictionPriority) = default;
    };

    EvictionWeight eviction_weight(RegisterBenefit benefit, Position length);

    // Coverage and splittability must describe the same slice as bounds.
    EvictionPriority compute_eviction_priority(const Bundle &bundle,
                                               const SliceBounds &bounds,
                                               const SliceCoverage &coverage,
                                               bool splittable);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PRIORITY_H
