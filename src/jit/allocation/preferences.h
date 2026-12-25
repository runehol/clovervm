#ifndef CL_JIT_ALLOCATION_PREFERENCES_H
#define CL_JIT_ALLOCATION_PREFERENCES_H

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/frequency.h"

#include <absl/container/inlined_vector.h>
#include <cstdint>
#include <span>

namespace cl::jit::allocation
{
    struct PlacementPreference
    {
        PhysicalLocation location;
        uint64_t benefit;
    };

    using PlacementPreferences = absl::InlinedVector<PlacementPreference, 4>;

    // Rebuild for an active, unassigned slice. Benefits estimate moves
    // eliminated before checking location eligibility or interference.
    void collect_preferences(const PackedProblem &problem,
                             const AllocationState &state, SliceId id,
                             std::span<const Frequency> frequencies,
                             PlacementPreferences &preferences);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PREFERENCES_H
