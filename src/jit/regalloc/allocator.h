#ifndef CL_JIT_REGALLOC_ALLOCATOR_H
#define CL_JIT_REGALLOC_ALLOCATOR_H

#include "jit/allocation_publication.h"
#include "jit/emission_assignments.h"
#include "jit/regalloc/publication.h"
#include "util/result.h"

#include <cstdint>

namespace cl::jit::regalloc
{
    // Owns both tables. All IDs refer to the original MachineSSA graph.
    struct RegisterAllocation
    {
        OccurrenceAssignments occurrence_assignments;
        RegisterTransferSchedule transfer_schedule;
        uint32_t managed_frame_spill_extent;  // Value slots below FP, including
                                              // padding.
    };

    // Requires published MachineSSA with no fixed stack cells below FP.
    Result<RegisterAllocation, RegisterAllocationError>
    allocate_registers(const ControlFlowGraph &graph,
                       const AllocationConstraints &constraints);

    Result<RegisterAllocatedCFG, RegisterAllocationError>
    allocate_and_materialize(CompilationSession &session,
                             const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_ALLOCATOR_H
