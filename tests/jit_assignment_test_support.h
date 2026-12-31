#ifndef CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H
#define CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H

#include "jit/emission_assignments.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit::test_support
{
    // Hand-built Machine graphs use the defining result's location for
    // each input unless the test specifies an explicit operand location.
    class HandAssignedLocations
    {
    public:
        void assign_result(InstructionId id, PhysicalLocation location)
        {
            occurrences_.insert_or_assign(Anchor::result(id), location);
        }

        void assign_temporary(InstructionId id, size_t index,
                              PhysicalLocation location)
        {
            occurrences_.insert_or_assign(Anchor::temporary(id, index),
                                          location);
        }

        void assign_input(Instruction instruction, size_t index,
                          PhysicalLocation location)
        {
            occurrences_.insert_or_assign(
                Anchor::operand(instruction.id(), index), location);
        }

        EffectiveAssignments
        finish(const ControlFlowGraph &graph,
               FrameLayout frame_layout = FrameLayout(0, 0, 0)) &&
        {
            for(const Block *block: graph.blocks())
                for(Instruction instruction: block->instructions())
                    visit_operand_references(
                        instruction, [&](uint32_t index, OperandClass cls,
                                         ValueRepresentationRequirement,
                                         InstructionId definition) {
                            if(cls != OperandClass::ProgramValue)
                                return;
                            const auto key =
                                Anchor::operand(instruction.id(), index);
                            // A fused flags-only comparison may deliberately
                            // have no materialized result.
                            const auto it =
                                occurrences_.find(Anchor::result(definition));
                            if(it == occurrences_.end())
                                return;
                            const PhysicalLocation source = it->second;
                            occurrences_.try_emplace(key, source);
                        });
            return {std::move(occurrences_), {}, frame_layout};
        }

    private:
        using Anchor = regalloc::OccurrenceAnchor;
        regalloc::OccurrenceAssignments occurrences_;
    };
}  // namespace cl::jit::test_support

#endif  // CL_TESTS_JIT_ASSIGNMENT_TEST_SUPPORT_H
