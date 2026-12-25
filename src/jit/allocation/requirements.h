#ifndef CL_JIT_ALLOCATION_REQUIREMENTS_H
#define CL_JIT_ALLOCATION_REQUIREMENTS_H

#include "jit/allocation/packing.h"

#include <span>
#include <variant>
#include <vector>

namespace cl::jit::allocation
{
    // Requires a finalized occurrence order whose length fits in
    // OccurrenceIndex.
    std::vector<OccurrenceIndex>
    build_next_change(const AllocationTarget &target,
                      std::span<const Occurrence> occurrences);

    struct Incompatible
    {
        OccurrenceIndex
            index;  // First conflict in the bundle's occurrence list.
    };

    using RequirementSummary = std::variant<LocationRequirement, Incompatible>;

    // Use the same target that supplied the bundle's next_change table.
    RequirementSummary summarize(const AllocationTarget &target,
                                 const Bundle &bundle,
                                 const SliceBounds &bounds);

    // The summary comes from a well-formed bundle of this type. Spill
    // candidates must come from the matching size class. Ignores occupancy.
    bool accepts(const AllocationTarget &target, AllocationType type,
                 const RequirementSummary &summary, PhysicalLocation location);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_REQUIREMENTS_H
