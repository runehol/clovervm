#ifndef CL_JIT_REGALLOC_PLACE_H
#define CL_JIT_REGALLOC_PLACE_H

#include "jit/regalloc/allocation_state.h"

#include <absl/container/inlined_vector.h>

namespace cl::jit::regalloc
{
    using EvictedSlices = absl::InlinedVector<SliceId, 4>;

    // Requires an active, unassigned slice and an eligible free placement
    // probed against the current occupancy of that location.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               FreePlacement placement);

    // Requires a permitted eviction and complete conflict marks for this
    // location in the current decision. No probe may survive the update.
    // Returns each displaced slice once, even if it owned several intervals.
    EvictedSlices place(AllocationState &state, const PackedProblem &problem,
                        SliceId id, PhysicalLocation location);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_PLACE_H
