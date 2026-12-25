#ifndef CL_JIT_ALLOCATION_PLACE_H
#define CL_JIT_ALLOCATION_PLACE_H

#include "jit/allocation/allocation_state.h"

namespace cl::jit::allocation
{
    // Requires an active, unassigned slice and an eligible free placement
    // probed against the current occupancy of that location.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               FreePlacement placement);

    // Requires a permitted eviction and complete conflict marks for this
    // location in the current decision. No probe may survive the update.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               PhysicalLocation location);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PLACE_H
