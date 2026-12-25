#ifndef CL_JIT_ALLOCATION_OCCURRENCE_PUBLICATION_H
#define CL_JIT_ALLOCATION_OCCURRENCE_PUBLICATION_H

#include "jit/allocation/problem.h"

#include <absl/container/flat_hash_map.h>

namespace cl::jit::allocation
{
    struct AllocationState;
    struct PackedProblem;

    using OccurrenceAssignments =
        absl::flat_hash_map<OccurrenceAnchor, PhysicalLocation>;

    namespace detail
    {
        // Requires a complete assignment. The returned map owns its entries.
        OccurrenceAssignments publish_occurrences(const PackedProblem &problem,
                                                  const AllocationState &state);
    }  // namespace detail
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_OCCURRENCE_PUBLICATION_H
