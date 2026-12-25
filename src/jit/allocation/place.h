#ifndef CL_JIT_ALLOCATION_PLACE_H
#define CL_JIT_ALLOCATION_PLACE_H

#include "jit/allocation/allocation_state.h"

namespace cl::jit::allocation
{
    // Requires an active, unassigned slice and an eligible free placement
    // probed against the current occupancy of that location.
    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               FreePlacement placement);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PLACE_H
