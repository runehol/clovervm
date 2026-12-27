#include "jit/aarch64_allocation_constraints.h"

#include "jit/compilation_storage.h"
#include "jit/control_flow_graph.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr uint8_t PlatformIntegerArgumentRegisterCount = 8;

        constexpr PhysicalRegister gpr(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::GPR, number);
        }

        constexpr PhysicalRegister simd(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::SIMD, number);
        }

        constexpr std::array GPRAllocationOrder = {
            gpr(0),  gpr(1),  gpr(2),  gpr(3),  gpr(4),  gpr(5),
            gpr(6),  gpr(7),  gpr(8),  gpr(9),  gpr(10), gpr(11),
            gpr(12), gpr(13), gpr(14), gpr(15), gpr(19), gpr(20),
            gpr(22), gpr(23), gpr(24), gpr(26), gpr(27), gpr(28),
        };
        constexpr ScratchPair GPRScratchRegisters = {gpr(16), gpr(17)};

        constexpr std::array SIMDAllocationOrder = {
            simd(0),  simd(1),  simd(2),  simd(3),  simd(4),  simd(5),
            simd(6),  simd(7),  simd(16), simd(17), simd(18), simd(19),
            simd(20), simd(21), simd(22), simd(23), simd(24), simd(25),
            simd(26), simd(27), simd(28), simd(29),
        };
        constexpr ScratchPair SIMDScratchRegisters = {simd(30), simd(31)};

        [[noreturn]] void unsupported_instruction(InstructionKind kind)
        {
            (void)kind;
            fatal("unsupported instruction in AArch64 allocation constraint "
                  "bring-up");
        }

        InstructionAllocationConstraints entry_parameter_constraints(
            Instruction parameter, size_t parameter_index,
            const std::optional<BytecodeStateOrder> &bytecode_state_order)
        {
            if(bytecode_state_order.has_value() &&
               parameter_index >= bytecode_state_order->n_parameters())
            {
                size_t frame_header_index =
                    parameter_index - bytecode_state_order->n_parameters();
                if(frame_header_index == FrameHeaderSize)
                {
                    if(parameter.kind() != InstructionKind::Parameter)
                    {
                        fatal("AArch64 bytecode entry accumulator must be "
                              "tagged");
                    }
                    return InstructionAllocationConstraints(
                        parameter, {},
                        ResultConstraint{AccessTiming::Late,
                                         LocationRequirement::fixed(
                                             PhysicalLocation::reg(gpr(20)))});
                }
                if(frame_header_index >= FrameHeaderSize)
                {
                    fatal("AArch64 bytecode entry has an unexpected "
                          "parameter");
                }

                int32_t frame_offset =
                    FrameHeaderPreviousFpOffset + int32_t(frame_header_index);
                bool pointer = frame_header_value_is_pointer(frame_offset);
                if((pointer &&
                    parameter.kind() != InstructionKind::ParameterPointer) ||
                   (!pointer && parameter.kind() != InstructionKind::Parameter))
                {
                    fatal("AArch64 bytecode frame-header parameter has the "
                          "wrong representation");
                }
                return InstructionAllocationConstraints(
                    parameter, {},
                    ResultConstraint{
                        AccessTiming::Late,
                        LocationRequirement::fixed(
                            PhysicalLocation::stack(StackLocation(
                                StackLocationKind::FrameHeader,
                                frame_offset *
                                    static_cast<int32_t>(sizeof(Value)))))});
            }

            if(parameter.kind() != InstructionKind::Parameter)
            {
                fatal("AArch64 allocation constraint bring-up does not "
                      "support F64 entry parameters");
            }
            if(parameter_index >= PlatformIntegerArgumentRegisterCount)
            {
                const size_t slot =
                    FrameHeaderSize +
                    (parameter_index - PlatformIntegerArgumentRegisterCount);
                const StackLocation incoming(
                    StackLocationKind::IncomingParameter,
                    static_cast<int32_t>(slot * sizeof(Value)));
                return InstructionAllocationConstraints(
                    parameter, {},
                    ResultConstraint{AccessTiming::Late,
                                     LocationRequirement::fixed(
                                         PhysicalLocation::stack(incoming))});
            }
            return InstructionAllocationConstraints(
                parameter, {},
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::reg(
                        gpr(static_cast<uint8_t>(parameter_index))))});
        }

        InstructionAllocationConstraints return_constraints(
            ReturnInstruction instruction,
            std::vector<ProgramValueUseConstraint> input_overrides)
        {
            input_overrides.emplace_back(
                ReturnInstruction::return_value_operand_index,
                AccessTiming::Early,
                LocationRequirement::fixed(PhysicalLocation::reg(gpr(0))));
            input_overrides.emplace_back(
                ReturnInstruction::previous_frame_pointer_operand_index,
                AccessTiming::Early,
                LocationRequirement::any_location(
                    RegisterPreference::PreferRegister));
            input_overrides.emplace_back(
                ReturnInstruction::return_code_object_operand_index,
                AccessTiming::Early,
                LocationRequirement::fixed(PhysicalLocation::reg(gpr(24))));
            input_overrides.emplace_back(
                ReturnInstruction::return_pc_operand_index, AccessTiming::Early,
                LocationRequirement::fixed(PhysicalLocation::reg(gpr(22))));
            return InstructionAllocationConstraints(instruction,
                                                    std::move(input_overrides));
        }

        InstructionAllocationConstraints bare_return_constraints(
            BareReturnInstruction instruction,
            std::vector<ProgramValueUseConstraint> input_overrides)
        {
            input_overrides.emplace_back(
                BareReturnInstruction::return_value_operand_index,
                AccessTiming::Early,
                LocationRequirement::fixed(PhysicalLocation::reg(gpr(0))));
            return InstructionAllocationConstraints(instruction,
                                                    std::move(input_overrides));
        }

        constexpr bool is_preserved_gpr(PhysicalRegister reg)
        {
            return reg.number() >= 19 && reg.number() <= 28;
        }

        enum class CallBoundary
        {
            Platform,
            Mapped
        };

        PhysicalLocation outgoing_argument(uint32_t slot)
        {
            return PhysicalLocation::stack(
                {StackLocationKind::OutgoingCallArgument,
                 static_cast<int32_t>(slot * sizeof(Value))});
        }

        std::vector<Clobber> call_clobbers(CallBoundary boundary,
                                           uint32_t outgoing_argument_slots)
        {
            const uint32_t slots =
                boundary == CallBoundary::Mapped ? outgoing_argument_slots : 0;
            std::vector<Clobber> result;
            result.reserve(GPRAllocationOrder.size() - 1 +
                           SIMDAllocationOrder.size() + slots);
            for(PhysicalRegister reg: GPRAllocationOrder)
            {
                // The fixed Late result already reserves x0.
                if(reg == gpr(0))
                    continue;
                if(boundary == CallBoundary::Platform && is_preserved_gpr(reg))
                    continue;
                result.push_back(
                    {PhysicalLocation::reg(reg), AllocationType::GPR64Raw});
            }
            for(PhysicalRegister reg: SIMDAllocationOrder)
            {
                result.push_back(
                    {PhysicalLocation::reg(reg), AllocationType::SIMD64});
            }
            // A staged argument cannot survive any mapped call in the shared
            // area.
            for(uint32_t slot = 0; slot < slots; ++slot)
                result.push_back(
                    {outgoing_argument(slot), AllocationType::GPR64Tagged});
            return result;
        }

        uint32_t first_managed_argument(Instruction instruction)
        {
            using Call = ManagedCallWithRefMapInstruction;
            using ClosureCall = ManagedClosureCallWithRefMapInstruction;
            assert(Call::accepts_kind(instruction.kind()) ||
                   ClosureCall::accepts_kind(instruction.kind()));
            return ClosureCall::accepts_kind(instruction.kind())
                       ? ClosureCall::arguments_operand_index
                       : Call::arguments_operand_index;
        }

        uint32_t count_outgoing_argument_slots(const ControlFlowGraph &graph)
        {
            uint32_t slots = 0;
            for(const Block *block: graph.blocks())
            {
                for(Instruction instruction: block->instructions())
                {
                    if(instruction.kind() !=
                           InstructionKind::ManagedCallWithRefMap &&
                       instruction.kind() !=
                           InstructionKind::ManagedClosureCallWithRefMap)
                        continue;
                    const uint32_t arity = instruction.operand_count() -
                                           first_managed_argument(instruction);
                    if(arity > PlatformIntegerArgumentRegisterCount)
                        slots = std::max(
                            slots,
                            arity - PlatformIntegerArgumentRegisterCount);
                }
            }
            return slots;
        }

        InstructionAllocationConstraints managed_call_constraints(
            Instruction instruction, uint32_t outgoing_argument_slots,
            std::vector<ProgramValueUseConstraint> input_overrides)
        {
            if(instruction.kind() ==
               InstructionKind::ManagedClosureCallWithRefMap)
            {
                input_overrides.emplace_back(
                    ManagedClosureCallWithRefMapInstruction::
                        closure_operand_index,
                    AccessTiming::Early,
                    LocationRequirement::fixed(PhysicalLocation::reg(gpr(20))));
            }
            const uint32_t first_argument = first_managed_argument(instruction);
            for(uint32_t index = first_argument;
                index < instruction.operand_count(); ++index)
            {
                const uint32_t argument = index - first_argument;
                const PhysicalLocation location =
                    argument < PlatformIntegerArgumentRegisterCount
                        ? PhysicalLocation::reg(
                              gpr(static_cast<uint8_t>(argument)))
                        : outgoing_argument(
                              argument - PlatformIntegerArgumentRegisterCount);
                input_overrides.emplace_back(
                    index, AccessTiming::Early,
                    LocationRequirement::fixed(location));
            }
            return InstructionAllocationConstraints(
                instruction, std::move(input_overrides),
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::reg(gpr(0)))},
                {},
                call_clobbers(CallBoundary::Mapped, outgoing_argument_slots));
        }

        InstructionAllocationConstraints native_call_constraints(
            Instruction instruction, uint32_t outgoing_argument_slots,
            std::vector<ProgramValueUseConstraint> input_overrides)
        {
            static_assert(NoSafepointCallInstruction::arguments_operand_index ==
                          0);
            static_assert(
                NativeCallWithRefMapInstruction::arguments_operand_index == 0);
            for(uint32_t index = 0; index < instruction.operand_count();
                ++index)
            {
                input_overrides.emplace_back(
                    index, AccessTiming::Early,
                    LocationRequirement::fixed(PhysicalLocation::reg(
                        gpr(static_cast<uint8_t>(index + 1)))));
            }
            return InstructionAllocationConstraints(
                instruction, std::move(input_overrides),
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::reg(gpr(0)))},
                {},
                call_clobbers(instruction.has_reference_map()
                                  ? CallBoundary::Mapped
                                  : CallBoundary::Platform,
                              outgoing_argument_slots));
        }

        InstructionAllocationConstraints
        box_f64_call_constraints(BoxF64Instruction instruction)
        {
            return InstructionAllocationConstraints(
                instruction,
                {{BoxF64Instruction::source_operand_index, AccessTiming::Early,
                  LocationRequirement::fixed(PhysicalLocation::reg(simd(0)))}},
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::reg(gpr(0)))});
        }

        InstructionAllocationConstraints gpr_temporary_constraints(
            Instruction instruction,
            std::vector<ProgramValueUseConstraint> input_overrides)
        {
            return InstructionAllocationConstraints(
                instruction, std::move(input_overrides), std::nullopt,
                {TemporaryConstraint(
                    LocationRequirement::any_register(RegisterClass::GPR))});
        }

        std::vector<ProgramValueUseConstraint>
        side_exit_argument_constraints(Instruction instruction)
        {
            std::vector<ProgramValueUseConstraint> result;
            if(!instruction.has_side_exit())
                return result;

            const uint32_t first = instruction.side_exit_argument_start();
            result.reserve(instruction.operand_count() - first);
            for(uint32_t i = first; i < instruction.operand_count(); ++i)
                result.emplace_back(i, AccessTiming::Late,
                                    LocationRequirement::any_location());
            return result;
        }
    }  // namespace

    Result<AllocationConstraints, RegisterAllocationError>
    make_aarch64_allocation_constraints(const ControlFlowGraph &graph)
    {
        using ConstraintResult =
            Result<AllocationConstraints, RegisterAllocationError>;
        assert(graph.is_published());
        assert(graph.ir_level() == IRLevel::MachineSSA);
        const Block *entry = graph.normal_entry_block();
        assert(entry != nullptr);

        // The last incoming parameter's FP displacement must fit in a
        // StackLocation.
        constexpr size_t max_slot =
            std::numeric_limits<int32_t>::max() / sizeof(Value);
        constexpr size_t max_parameters = PlatformIntegerArgumentRegisterCount +
                                          (max_slot + 1 - FrameHeaderSize);
        const size_t parameter_count =
            graph.bytecode_state_order()
                ? graph.bytecode_state_order()->n_parameters()
                : entry->parameters().size();
        if(parameter_count > max_parameters)
            fatal("JIT incoming parameter offset exceeds the signed 32-bit "
                  "range");

        const uint32_t incoming_parameter_slots =
            parameter_count > PlatformIntegerArgumentRegisterCount
                ? static_cast<uint32_t>(parameter_count -
                                        PlatformIntegerArgumentRegisterCount)
                : 0;
        const uint32_t outgoing_argument_slots =
            count_outgoing_argument_slots(graph);
        std::vector<InstructionAllocationConstraints> overrides;
        overrides.reserve(entry->parameters().size() + graph.blocks().size());

        for(size_t index = 0; index < entry->parameters().size(); ++index)
        {
            overrides.push_back(
                entry_parameter_constraints(entry->parameter_at(index), index,
                                            graph.bytecode_state_order()));
        }

        for(const Block *block: graph.blocks())
        {
            assert(block != nullptr);

            for(Instruction instruction: block->instructions())
            {
                std::vector<ProgramValueUseConstraint> input_overrides =
                    side_exit_argument_constraints(instruction);
                switch(CL_JIT_MACHINE_SSA_INSTRUCTION_MATCH(instruction))
                {
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(PollWithRefMap)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(Const)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(ConstF64)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(Uninitialized)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(Mov)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(MovF64)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(MovPointer)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(UnboxF64)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(AddSMIWithSideExit)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(SubSMIWithSideExit)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        ValidityCellGuardWithSideExit)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        InlineTagGuardWithSideExit)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        ResumeInInterpreterWithSideExit)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(ExitToInterpreter)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(ConditionalBranch)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        UnconditionalBranch)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        SaveLinkRegisterToFrame)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        RestoreLinkRegisterFromFrame)
                    {
                        if(!input_overrides.empty())
                        {
                            overrides.emplace_back(instruction,
                                                   std::move(input_overrides));
                        }
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        BinaryLogicalSMI, logical_instruction)
                    {
                        if(!input_overrides.empty())
                        {
                            overrides.emplace_back(logical_instruction,
                                                   std::move(input_overrides));
                        }
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        UnaryArithmeticF64, arithmetic_instruction)
                    {
                        if(!input_overrides.empty())
                        {
                            overrides.emplace_back(arithmetic_instruction,
                                                   std::move(input_overrides));
                        }
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        BinaryArithmeticF64, arithmetic_instruction)
                    {
                        if(!input_overrides.empty())
                        {
                            overrides.emplace_back(arithmetic_instruction,
                                                   std::move(input_overrides));
                        }
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        ShapeGuardWithSideExit, guard_instruction)
                    {
                        if(!input_overrides.empty())
                        {
                            overrides.emplace_back(guard_instruction,
                                                   std::move(input_overrides));
                        }
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(MulSMIWithSideExit)
                    {
                        input_overrides.emplace_back(
                            MulSMIWithSideExitInstruction::lhs_operand_index,
                            AccessTiming::Late,
                            LocationRequirement::any_register(
                                RegisterClass::GPR));
                        input_overrides.emplace_back(
                            MulSMIWithSideExitInstruction::rhs_operand_index,
                            AccessTiming::Late,
                            LocationRequirement::any_register(
                                RegisterClass::GPR));
                        overrides.push_back(gpr_temporary_constraints(
                            instruction, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(IsComparison,
                                                               comparison)
                    {
                        overrides.push_back(gpr_temporary_constraints(
                            comparison, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        BinaryComparisonSMI, comparison)
                    {
                        overrides.push_back(gpr_temporary_constraints(
                            comparison, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_FAMILY_CASE(
                        BinaryComparisonF64, comparison)
                    {
                        overrides.push_back(gpr_temporary_constraints(
                            comparison, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_CASE(Return,
                                                        return_instruction)
                    {
                        overrides.push_back(return_constraints(
                            return_instruction, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_CASE(BareReturn,
                                                        return_instruction)
                    {
                        overrides.push_back(bare_return_constraints(
                            return_instruction, std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        ManagedCallWithRefMap)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        ManagedClosureCallWithRefMap)
                    {
                        overrides.push_back(managed_call_constraints(
                            instruction, outgoing_argument_slots,
                            std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(NoSafepointCall)
                    CL_JIT_MACHINE_SSA_INSTRUCTION_KIND_CASE(
                        NativeCallWithRefMap)
                    {
                        // x0 carries the implicit ThreadState argument.
                        if(instruction.operand_count() >=
                           PlatformIntegerArgumentRegisterCount)
                        {
                            return ConstraintResult::error(
                                RegisterAllocationError::
                                    UnsupportedNativeCallArity);
                        }
                        overrides.push_back(native_call_constraints(
                            instruction, outgoing_argument_slots,
                            std::move(input_overrides)));
                        break;
                    }

                    CL_JIT_MACHINE_SSA_INSTRUCTION_CASE(BoxF64, box_instruction)
                    {
                        overrides.push_back(
                            box_f64_call_constraints(box_instruction));
                        break;
                    }

                    default:
                        unsupported_instruction(instruction.kind());
                }
            }
        }

        RegisterSet preserved_gprs;
        for(PhysicalRegister reg: GPRAllocationOrder)
            if(is_preserved_gpr(reg))
                preserved_gprs.insert(reg);

        AllocationTarget target(
            {RegisterClass::GPR, GPRAllocationOrder, GPRScratchRegisters,
             preserved_gprs},
            {RegisterClass::SIMD, SIMDAllocationOrder, SIMDScratchRegisters});
        return ConstraintResult::ok(AllocationConstraints(
            std::move(target), std::move(overrides), incoming_parameter_slots,
            outgoing_argument_slots));
    }

}  // namespace cl::jit
