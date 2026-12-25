#ifndef CL_JIT_REGALLOC_PREFERENCES_H
#define CL_JIT_REGALLOC_PREFERENCES_H

#include "jit/regalloc/allocation_state.h"
#include "jit/regalloc/frequency.h"

#include <absl/container/inlined_vector.h>
#include <cstdint>
#include <span>

namespace cl::jit::regalloc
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
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_PREFERENCES_H
