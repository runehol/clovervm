#ifndef CL_JIT_ALLOCATION_PLACEMENT_SEARCH_H
#define CL_JIT_ALLOCATION_PLACEMENT_SEARCH_H

#include "jit/allocation/probe_order.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace cl::jit::allocation
{
    enum class Fallback : uint8_t
    {
        Spill,
        Split,
        Blocked
    };

    Fallback fallback(const Slice &slice);

    struct PlacementSearch
    {
        PlacementPreferences preferences;
        ProbeOrder order;
        // On exhaustion, saved in probe order for eviction and splitting.
        // These borrow the problem and state. Clear before Place or Split.
        std::vector<ConflictProbe> conflicts;

        // Requires an active, unassigned slice. Deferred slices fall back
        // to fresh storage on exhaustion and never retain conflicts.
        [[nodiscard]] std::optional<FreePlacement> find_free_placement(
            const AllocationTarget &target, const PackedProblem &problem,
            const AllocationState &state, SliceId id,
            std::span<const Frequency> frequencies, uint64_t rotation_counter);

        // After an unsuccessful free search for this slice. Success leaves
        // marks ready for place(). Failure preserves the probes for splitting.
        [[nodiscard]] std::optional<PhysicalLocation>
        choose_eviction(AllocationState &state, SliceId id);

        // After failed placement and eviction with Fallback::Spill. Consumes
        // the search scratch. Only a fresh slot can fail (offset overflow).
        [[nodiscard]] std::optional<FreePlacement>
        choose_spill(const PackedProblem &problem, AllocationState &state,
                     SliceId id);
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PLACEMENT_SEARCH_H
