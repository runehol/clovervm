#ifndef CL_JIT_REGALLOC_SLICE_BOUNDS_H
#define CL_JIT_REGALLOC_SLICE_BOUNDS_H

#include "jit/regalloc/problem.h"

#include <optional>

namespace cl::jit::regalloc
{
    // The half-open occurrence range in a bundle and its split points.
    struct SliceBounds
    {
        OccurrenceIndex begin_idx;
        OccurrenceIndex end_idx;
        std::optional<Position> incoming;
        std::optional<Position> outgoing;
    };
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_SLICE_BOUNDS_H
