#ifndef CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H
#define CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H

#include "jit/frame_layout.h"
#include "jit/reference_map.h"
#include "jit/regalloc/problem.h"
#include "jit/regalloc/reference_map_site.h"
#include "jit/register_transfer_schedule.h"
#include "jit/transfer_schedule.h"

#include <absl/container/btree_map.h>
#include <absl/container/flat_hash_map.h>

#include <span>
#include <vector>

namespace cl::jit::regalloc
{
    class RegisterAllocationResult;
    struct PackedProblem;

    using OccurrenceAssignments =
        absl::flat_hash_map<OccurrenceAnchor, PhysicalLocation>;

    struct RegisterTransferPlan
    {
        absl::btree_map<Position, ParallelTransfer> splits;
        absl::flat_hash_map<BlockEdgeId, ParallelTransfer> edges;
    };

    // Owns its tables. All IDs refer to the original MachineSSA graph.
    struct RegisterAllocation
    {
        OccurrenceAssignments occurrence_assignments;
        RegisterTransferSchedule transfer_schedule;
        std::vector<UnresolvedReferenceMap> reference_maps;
        FrameLayout frame_layout;
    };

    // Walk the slices once, filling the empty occurrence map and reference
    // maps. Sites are ordered by Early position and index the supplied maps.
    RegisterTransferPlan
    publish_slices(const PackedProblem &problem,
                   const RegisterAllocationResult &assigned,
                   OccurrenceAssignments &locations,
                   std::span<const ReferenceMapSite> sites = {},
                   std::span<UnresolvedReferenceMap> maps = {});

    // Attach transfers using the unchanged MachineSSA graph used for scanning.
    RegisterAllocation publish(const ControlFlowGraph &graph,
                               const PackedProblem &problem,
                               const RegisterAllocationResult &assigned,
                               std::span<const ReferenceMapSite> sites,
                               FrameLayout frame_layout);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_OCCURRENCE_PUBLICATION_H
