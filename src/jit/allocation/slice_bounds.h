#ifndef CL_JIT_ALLOCATION_SLICE_BOUNDS_H
#define CL_JIT_ALLOCATION_SLICE_BOUNDS_H

#include "jit/allocation/problem.h"

#include <cstddef>
#include <optional>

namespace cl::jit::allocation
{
    // The half-open occurrence range in a bundle and its split points.
    struct SliceBounds
    {
        size_t begin_idx;
        size_t end_idx;
        std::optional<Position> incoming;
        std::optional<Position> outgoing;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SLICE_BOUNDS_H
