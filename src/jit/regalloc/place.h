#ifndef CL_JIT_REGALLOC_PLACE_H
#define CL_JIT_REGALLOC_PLACE_H

#include "jit/regalloc/allocation_state.h"

namespace cl::jit::regalloc
{
    // Requires an active, unassigned slice and an eligible free placement
    // probed against the current occupancy of that location.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               FreePlacement placement);

    // Requires a permitted eviction and complete conflict marks for this
    // location in the current decision. No probe may survive the update.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               PhysicalLocation location);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_PLACE_H
