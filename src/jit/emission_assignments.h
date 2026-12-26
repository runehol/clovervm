#ifndef CL_JIT_EMISSION_ASSIGNMENTS_H
#define CL_JIT_EMISSION_ASSIGNMENTS_H

#include "jit/cfg_materializer.h"
#include "jit/regalloc/publication.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    class EffectiveAssignments
    {
    public:
        EffectiveAssignments(regalloc::OccurrenceAssignments occurrences,
                             InstructionIdOverlay overlay)
            : occurrences_(std::move(occurrences)), overlay_(std::move(overlay))
        {
        }

        PhysicalLocation input(Instruction instruction, size_t index) const
        {
            InstructionId id = instruction.id();
            if(instruction.kind() == InstructionKind::ConditionalBranch)
                id = original_id(id);
            return occurrences_.at(
                regalloc::OccurrenceAnchor::operand(id, index));
        }

        PhysicalLocation result(InstructionId id) const
        {
            return occurrences_.at(regalloc::OccurrenceAnchor::result(id));
        }

        PhysicalLocation temporary(InstructionId id, size_t index) const
        {
            return occurrences_.at(
                regalloc::OccurrenceAnchor::temporary(original_id(id), index));
        }

        InstructionId original_id(InstructionId id) const
        {
            return overlay_.original_id(id);
        }

    private:
        regalloc::OccurrenceAssignments occurrences_;
        InstructionIdOverlay overlay_;
    };

    // The session owns both graphs. The lookup tables outlive the schedule.
    struct RegisterAllocatedCFG
    {
        ControlFlowGraph *graph;
        EffectiveAssignments assignments;
        uint32_t managed_frame_spill_extent;
    };
}  // namespace cl::jit

#endif  // CL_JIT_EMISSION_ASSIGNMENTS_H
