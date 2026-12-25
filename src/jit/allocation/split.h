#ifndef CL_JIT_ALLOCATION_SPLIT_H
#define CL_JIT_ALLOCATION_SPLIT_H

#include "jit/allocation/packing.h"

#include <optional>

namespace cl::jit::allocation
{
    struct Cut
    {
        OccurrenceIndex index;
        // Absent when the right child starts with an independent definition.
        std::optional<Position> transfer;

        friend bool operator==(Cut, Cut) = default;
    };

    // For valid bounds, return a fallback cut iff the slice is splittable.
    // Applying a cut also requires the slice to be unassigned.
    std::optional<Cut> find_cut(const Bundle &bundle,
                                const SliceBounds &bounds);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPLIT_H
