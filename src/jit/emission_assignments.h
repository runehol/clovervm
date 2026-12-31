#ifndef CL_JIT_EMISSION_ASSIGNMENTS_H
#define CL_JIT_EMISSION_ASSIGNMENTS_H

#include "jit/cfg_materializer.h"
#include "jit/frame_layout.h"
#include "jit/regalloc/publication.h"

#include <cstddef>
#include <utility>

namespace cl::jit
{
    class EffectiveAssignments
    {
    public:
        EffectiveAssignments(regalloc::OccurrenceAssignments occurrences,
                             InstructionIdOverlay overlay,
                             FrameLayout frame_layout)
            : occurrences_(std::move(occurrences)),
              overlay_(std::move(overlay)), frame_layout_(frame_layout)
        {
        }

        const FrameLayout &frame_layout() const { return frame_layout_; }

        ResolvedLocation input(Instruction instruction, size_t index) const
        {
            InstructionId id = instruction.id();
            if(instruction.kind() == InstructionKind::ConditionalBranch)
                id = original_id(id);
            return lookup(regalloc::OccurrenceAnchor::operand(id, index));
        }

        ResolvedLocation result(InstructionId id) const
        {
            return lookup(regalloc::OccurrenceAnchor::result(id));
        }

        ResolvedLocation temporary(InstructionId id, size_t index) const
        {
            return lookup(
                regalloc::OccurrenceAnchor::temporary(original_id(id), index));
        }

        InstructionId original_id(InstructionId id) const
        {
            return overlay_.original_id(id);
        }

    private:
        ResolvedLocation lookup(regalloc::OccurrenceAnchor anchor) const
        {
            return frame_layout_.project(occurrences_.at(anchor));
        }

        regalloc::OccurrenceAssignments occurrences_;
        InstructionIdOverlay overlay_;
        FrameLayout frame_layout_;
    };

    // The session owns both graphs. The lookup tables outlive the schedule.
    struct RegisterAllocatedCFG
    {
        ControlFlowGraph *graph;
        EffectiveAssignments assignments;
    };
}  // namespace cl::jit

#endif  // CL_JIT_EMISSION_ASSIGNMENTS_H
