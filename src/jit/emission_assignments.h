#ifndef CL_JIT_EMISSION_ASSIGNMENTS_H
#define CL_JIT_EMISSION_ASSIGNMENTS_H

#include "jit/allocation_publication.h"
#include "jit/cfg_materializer.h"
#include "jit/location_assignments.h"

#include <cstddef>

namespace cl::jit
{
    // The legacy materializer rewrites each use to name the definition
    // holding its value at that instruction.
    class LegacyAssignments
    {
    public:
        explicit LegacyAssignments(const LocationAssignments &locations)
            : locations_(locations)
        {
        }

        InstructionId original_id(InstructionId id) const { return id; }

        PhysicalLocation input(Instruction instruction,
                               size_t operand_index) const
        {
            return result(
                InstructionId(instruction.operand_word(operand_index)));
        }

        PhysicalLocation result(InstructionId id) const
        {
            return locations_.location_for(id);
        }

        PhysicalLocation temporary(InstructionId id, size_t index) const
        {
            return locations_.location_for(id, index);
        }

    private:
        const LocationAssignments &locations_;
    };

    // Borrow both tables from the backend's AllocationAndCFG.
    class EffectiveAssignments
    {
    public:
        EffectiveAssignments(const OccurrenceAssignments &assignments,
                             const InstructionIdOverlay &overlay)
            : assignments_(assignments), overlay_(overlay)
        {
        }

        InstructionId original_id(InstructionId id) const
        {
            return overlay_.original_id(id);
        }

        PhysicalLocation input(Instruction instruction,
                               size_t operand_index) const
        {
            // Only conditional branches acquire a new ID and retain a
            // program-value input. The condition operand itself is unchanged.
            if(instruction.kind() == InstructionKind::ConditionalBranch)
            {
                return assignments_.input_at(original_id(instruction.id()),
                                             instruction, operand_index);
            }
            return assignments_.input(instruction, operand_index);
        }

        PhysicalLocation result(InstructionId id) const
        {
            return assignments_.result(id);
        }

        PhysicalLocation temporary(InstructionId id, size_t index) const
        {
            return assignments_.temporary(original_id(id), index);
        }

    private:
        const OccurrenceAssignments &assignments_;
        const InstructionIdOverlay &overlay_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_EMISSION_ASSIGNMENTS_H
