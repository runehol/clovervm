#ifndef CL_JIT_REGALLOC_ALLOCATOR_H
#define CL_JIT_REGALLOC_ALLOCATOR_H

#include "jit/allocation_publication.h"
#include "jit/cfg_materializer.h"
#include "jit/regalloc/publication.h"
#include "util/result.h"

#include <cstddef>
#include <cstdint>
#include <utility>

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

    class EffectiveAssignments
    {
    public:
        EffectiveAssignments(OccurrenceAssignments occurrences,
                             InstructionIdOverlay overlay)
            : occurrences_(std::move(occurrences)), overlay_(std::move(overlay))
        {
        }

        PhysicalLocation input(Instruction instruction, size_t index) const
        {
            InstructionId id = instruction.id();
            if(instruction.kind() == InstructionKind::ConditionalBranch)
                id = overlay_.original_id(id);
            return occurrences_.at(OccurrenceAnchor::operand(id, index));
        }

        PhysicalLocation result(InstructionId id) const
        {
            return occurrences_.at(OccurrenceAnchor::result(id));
        }

        PhysicalLocation temporary(InstructionId id, size_t index) const
        {
            return occurrences_.at(
                OccurrenceAnchor::temporary(overlay_.original_id(id), index));
        }

    private:
        OccurrenceAssignments occurrences_;
        InstructionIdOverlay overlay_;
    };

    // The session owns both graphs. The lookup tables outlive the schedule.
    struct RegisterAllocatedCFG
    {
        ControlFlowGraph *graph;
        EffectiveAssignments assignments;
        uint32_t managed_frame_spill_extent;
    };

    Result<RegisterAllocatedCFG, RegisterAllocationError>
    allocate_and_materialize(CompilationSession &session,
                             const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_ALLOCATOR_H
