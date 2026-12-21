#include "jit/aarch64_transition.h"

#include "jit/control_flow_graph.h"
#include "jit/emission_assignments.h"
#include "jit/location_assignments.h"
#include "jit/transition_executor.h"
#include "jit/transition_program_emitter.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>

#include <cassert>
#include <limits>
#include <utility>
#include <vector>

namespace cl::jit
{
    static_assert(AArch64TransitionRegisterSlotCount ==
                  TransitionExecutionContext::RegisterFileSlotCount);

    TransitionLocation aarch64_transition_location(PhysicalLocation location)
    {
        if(location.is_stack())
        {
            int32_t frame_offset = location.stack().frame_offset();
            assert(frame_offset >= std::numeric_limits<int16_t>::min());
            assert(frame_offset <= std::numeric_limits<int16_t>::max());
            return TransitionLocation::stack(
                static_cast<int16_t>(frame_offset));
        }

        PhysicalRegister reg = location.reg();
        assert(reg.number() < 32);
        switch(reg.register_class())
        {
            case RegisterClass::GPR:
                return TransitionLocation::register_file(
                    AArch64TransitionGPRBase + reg.number());
            case RegisterClass::SIMD:
                return TransitionLocation::register_file(
                    AArch64TransitionSIMDBase + reg.number());
            case RegisterClass::Count:
                break;
        }
        fatal("invalid AArch64 transition register class");
    }

    namespace
    {
        SideExitRegionId side_exit_region(Instruction instruction)
        {
            switch(CL_JIT_INSTRUCTION_MATCH(instruction))
            {
                CL_JIT_INSTRUCTION_FAMILY_CASE(BinaryArithmeticSMIWithSideExit,
                                               owner)
                {
                    return owner.side_exit_region();
                }
                CL_JIT_INSTRUCTION_FAMILY_CASE(ShapeGuardWithSideExit, owner)
                {
                    return owner.side_exit_region();
                }
                CL_JIT_INSTRUCTION_CASE(ValidityCellGuardWithSideExit, owner)
                {
                    return owner.side_exit_region();
                }
                CL_JIT_INSTRUCTION_CASE(InlineTagGuardWithSideExit, owner)
                {
                    return owner.side_exit_region();
                }
                CL_JIT_INSTRUCTION_CASE(ResumeInInterpreterWithSideExit, owner)
                {
                    return owner.side_exit_region();
                }
                default:
                    fatal("unhandled AArch64 side-exit owner");
            }
        }
    }  // namespace

    template <typename Assignments>
    SideExitBindings
    build_aarch64_side_exit_bindings(const ControlFlowGraph &graph,
                                     const Assignments &assignments)
    {
        assert(graph.is_published());
        SideExitBindings result;
        absl::flat_hash_map<SideExitBinding, SideExitBindingId> interned;
        for(const Block *block: graph.blocks())
        {
            for(Instruction owner: block->instructions())
            {
                uint32_t first = owner.side_exit_argument_start();
                if(first == InstructionFamilyMetadata::NoSideExitArguments)
                {
                    continue;
                }

                // Recovery operands form the trailing range, which can be
                // empty.
                SideExitBinding binding{side_exit_region(owner), {}};
                size_t end = owner.operand_count();
                binding.arguments.reserve(end - first);
                for(size_t i = first; i < end; ++i)
                {
                    binding.arguments.push_back(aarch64_transition_location(
                        assignments.input(owner, i)));
                }

                // IDs follow first occurrence, independent of hash iteration
                // order.
                SideExitBindingId next(
                    static_cast<uint32_t>(result.bindings_.size()));
                auto [it, inserted] = interned.try_emplace(binding, next);
                if(inserted)
                {
                    result.bindings_.push_back(std::move(binding));
                }
                result.owners_.emplace(owner.id(), it->second);
            }
        }
        return result;
    }

    template SideExitBindings
    build_aarch64_side_exit_bindings(const ControlFlowGraph &,
                                     const LegacyAssignments &);
    template SideExitBindings
    build_aarch64_side_exit_bindings(const ControlFlowGraph &,
                                     const EffectiveAssignments &);

    std::vector<TransitionInstruction>
    emit_aarch64_bound_side_exit_transition_program(
        const CompilationStorage &storage,
        const BytecodeStateOrder &state_order, LegacySideExitBinding binding,
        const LocationAssignments &locations)
    {
        std::vector<TransitionLocation> argument_locations;
        argument_locations.reserve(binding.arguments.size());
        for(size_t index = 0; index < binding.arguments.size(); ++index)
        {
            argument_locations.push_back(aarch64_transition_location(
                locations.location_for(binding.arguments[index])));
        }

        return emit_side_exit_transition_program(storage, state_order, binding,
                                                 argument_locations);
    }

}  // namespace cl::jit
