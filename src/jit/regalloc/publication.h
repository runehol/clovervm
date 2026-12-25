#ifndef CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H
#define CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H

#include "jit/regalloc/problem.h"
#include "jit/transfer_schedule.h"

#include <absl/container/flat_hash_map.h>

namespace cl::jit::regalloc
{
    struct AllocationState;
    struct PackedProblem;

    using OccurrenceAssignments =
        absl::flat_hash_map<OccurrenceAnchor, PhysicalLocation>;

    struct PublishedRegisterAllocation
    {
        OccurrenceAssignments assignments;
        absl::flat_hash_map<Position, ParallelTransfer> splits;
        absl::flat_hash_map<BlockEdgeId, ParallelTransfer> edges;
    };

    // Requires a complete assignment. The publication owns its tables.
    PublishedRegisterAllocation publish(const PackedProblem &problem,
                                        const AllocationState &state);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H
