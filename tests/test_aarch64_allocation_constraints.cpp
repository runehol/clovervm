#include "jit/aarch64_allocation_constraints.h"

#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit/regalloc/live_range_scanner.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <span>

namespace cl::jit
{
    namespace
    {
        constexpr PhysicalRegister x(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::GPR, number);
        }

        constexpr PhysicalRegister v(uint8_t number)
        {
            return PhysicalRegister(RegisterClass::SIMD, number);
        }

        const InstructionAllocationConstraints *
        find_override(const AllocationConstraints &constraints,
                      Instruction instruction)
        {
            for(const InstructionAllocationConstraints &candidate:
                constraints.instruction_overrides())
            {
                if(candidate.instruction_id() == instruction.id())
                {
                    return &candidate;
                }
            }
            return nullptr;
        }

        TaggedValueRef emplace_constant(GraphBuilder &builder, Block *block,
                                        Value value = Value::None())
        {
            return TaggedValueRef(
                builder.emplace_instruction<ConstInstruction>(block, value));
        }

        SideExitRegionId make_single_argument_region(GraphBuilder &builder,
                                                     ProgramValueRef argument,
                                                     BytecodePCOffset pc)
        {
            EXPECT_EQ(ValueRepresentation::TaggedValue,
                      builder.storage()
                          ->instruction(argument.instruction_id())
                          .value_representation());
            ParameterInstruction parameter =
                builder.make_instruction<ParameterInstruction>();
            std::array<ProgramValueRef, 1> captured = {
                ProgramValueRef(parameter)};
            ExitToInterpreterInstruction exit =
                builder.make_instruction<ExitToInterpreterInstruction>(captured,
                                                                       pc);
            std::array<InstructionId, 1> parameters = {parameter.id()};
            std::array<InstructionId, 1> instructions = {exit.id()};
            return builder.make_side_exit_region(parameters, instructions)
                ->id();
        }

        Value trusted_unary_handler(ThreadState *, Value value)
        {
            return value;
        }

        Value trusted_binary_handler(ThreadState *, Value left, Value)
        {
            return left;
        }

        Value trusted_ternary_handler(ThreadState *, Value first, Value, Value)
        {
            return first;
        }

    }  // namespace

    TEST(AArch64AllocationConstraints,
         DefinesInitialGPRClassAndPlatformEntryABI)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction first =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction second =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction third =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(third));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);

        const AllocationTarget &target = constraints.target();
        const RegisterClassDefinition &gprs =
            target.register_class(RegisterClass::GPR);
        EXPECT_EQ(RegisterClass::GPR, gprs.register_class());
        EXPECT_EQ(24u, gprs.members().size());
        EXPECT_TRUE(gprs.members().contains(x(0)));
        EXPECT_TRUE(gprs.members().contains(x(15)));
        EXPECT_TRUE(gprs.members().contains(x(19)));
        EXPECT_TRUE(gprs.members().contains(x(20)));
        EXPECT_TRUE(gprs.members().contains(x(22)));
        EXPECT_TRUE(gprs.members().contains(x(24)));
        EXPECT_TRUE(gprs.members().contains(x(28)));
        EXPECT_FALSE(gprs.members().contains(x(16)));
        EXPECT_FALSE(gprs.members().contains(x(17)));
        EXPECT_FALSE(gprs.members().contains(x(18)));
        EXPECT_FALSE(gprs.members().contains(x(21)));
        EXPECT_FALSE(gprs.members().contains(x(25)));
        EXPECT_FALSE(gprs.members().contains(x(29)));
        EXPECT_FALSE(gprs.members().contains(x(30)));
        ASSERT_EQ(24u, gprs.allocation_order().size());
        EXPECT_EQ(x(0), gprs.allocation_order().front());
        EXPECT_EQ(x(28), gprs.allocation_order().back());
        EXPECT_EQ(8u, gprs.requires_preservation().size());
        for(PhysicalRegister reg: gprs.allocation_order())
            EXPECT_EQ(reg.number() >= 19,
                      gprs.requires_preservation().contains(reg));
        auto scratch = target.materialization_scratch();
        EXPECT_EQ(x(16), scratch.gpr.saved);
        EXPECT_EQ(x(17), scratch.gpr.temporary);

        const RegisterClassDefinition &simd =
            target.register_class(RegisterClass::SIMD);
        EXPECT_EQ(RegisterClass::SIMD, simd.register_class());
        EXPECT_EQ(22u, simd.members().size());
        EXPECT_TRUE(simd.members().contains(v(0)));
        EXPECT_TRUE(simd.members().contains(v(7)));
        EXPECT_FALSE(simd.members().contains(v(8)));
        EXPECT_FALSE(simd.members().contains(v(15)));
        EXPECT_TRUE(simd.members().contains(v(16)));
        EXPECT_FALSE(simd.members().contains(v(30)));
        EXPECT_FALSE(simd.members().contains(v(31)));
        ASSERT_EQ(22u, simd.allocation_order().size());
        EXPECT_EQ(v(0), simd.allocation_order().front());
        EXPECT_EQ(v(29), simd.allocation_order().back());
        EXPECT_EQ(0u, simd.requires_preservation().size());
        EXPECT_EQ(v(30), scratch.simd.saved);
        EXPECT_EQ(v(31), scratch.simd.temporary);

        for(AllocationType type:
            {AllocationType::GPR32Raw, AllocationType::GPR64Raw,
             AllocationType::GPR64Tagged, AllocationType::SIMD64,
             AllocationType::SIMD128})
        {
            const ScratchPair pair = scratch_for(scratch, type);
            EXPECT_FALSE(
                target.valid_fixed(type, PhysicalLocation::reg(pair.saved)));
            EXPECT_FALSE(target.valid_fixed(
                type, PhysicalLocation::reg(pair.temporary)));
            for(PhysicalRegister reg:
                target.register_class(register_class(type)).allocation_order())
                EXPECT_TRUE(
                    target.valid_fixed(type, PhysicalLocation::reg(reg)));
        }

        ASSERT_EQ(4u, constraints.instruction_overrides().size());
        std::array<Instruction, 3> parameters = {first, second, third};
        for(size_t index = 0; index < parameters.size(); ++index)
        {
            const InstructionAllocationConstraints *parameter =
                find_override(constraints, parameters[index]);
            ASSERT_NE(nullptr, parameter);
            ASSERT_TRUE(parameter->result_override().has_value());
            EXPECT_EQ(x(static_cast<uint8_t>(index)),
                      parameter->result_override()
                          ->requirement.fixed_location()
                          .reg());
        }

        const InstructionAllocationConstraints *return_override =
            find_override(constraints, return_instruction);
        ASSERT_NE(nullptr, return_override);
        ASSERT_EQ(1u, return_override->input_overrides().size());
        EXPECT_EQ(BareReturnInstruction::return_value_operand_index,
                  return_override->input_overrides()[0].operand_index);
        EXPECT_EQ(x(0), return_override->input_overrides()[0]
                            .requirement.fixed_location()
                            .reg());
    }

    TEST(AArch64AllocationConstraints,
         FixesBytecodeEntryAccumulatorAndFrameHeaderLocations)
    {
        test::VmTestContext context;
        CodeObject *code_object = context.compile_file(L"pass\n");
        code_object->function_signature.n_parameters = 1;

        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<Instruction, FrameHeaderSize> frame_header = {
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
            builder.emplace_parameter<ParameterInstruction>(entry),
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
        };
        ParameterInstruction accumulator =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ReturnInstruction return_instruction =
            builder.emplace_instruction<ReturnInstruction>(
                entry, TaggedValueRef(argument), PointerRef(frame_header[0]),
                TaggedValueRef(frame_header[2]), PointerRef(frame_header[3]));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);

        const InstructionAllocationConstraints *argument_constraints =
            find_override(constraints, argument);
        ASSERT_NE(nullptr, argument_constraints);
        ASSERT_TRUE(argument_constraints->result_override().has_value());
        EXPECT_EQ(x(0), argument_constraints->result_override()
                            ->requirement.fixed_location()
                            .reg());

        const InstructionAllocationConstraints *accumulator_constraints =
            find_override(constraints, accumulator);
        ASSERT_NE(nullptr, accumulator_constraints);
        ASSERT_TRUE(accumulator_constraints->result_override().has_value());
        EXPECT_EQ(x(20), accumulator_constraints->result_override()
                             ->requirement.fixed_location()
                             .reg());

        for(size_t index = 0; index < frame_header.size(); ++index)
        {
            const InstructionAllocationConstraints *header_constraints =
                find_override(constraints, frame_header[index]);
            ASSERT_NE(nullptr, header_constraints);
            ASSERT_TRUE(header_constraints->result_override().has_value());
            PhysicalLocation location = header_constraints->result_override()
                                            ->requirement.fixed_location();
            ASSERT_TRUE(location.is_stack());
            EXPECT_EQ(int32_t(index) * 8, location.stack().byte_offset());
        }

        const InstructionAllocationConstraints *return_constraints =
            find_override(constraints, return_instruction);
        ASSERT_NE(nullptr, return_constraints);
        ASSERT_EQ(4u, return_constraints->input_overrides().size());
        EXPECT_EQ(ReturnInstruction::return_value_operand_index,
                  return_constraints->input_overrides()[0].operand_index);
        EXPECT_EQ(x(0), return_constraints->input_overrides()[0]
                            .requirement.fixed_location()
                            .reg());
        EXPECT_EQ(ReturnInstruction::previous_frame_pointer_operand_index,
                  return_constraints->input_overrides()[1].operand_index);
        EXPECT_EQ(LocationRequirement::Kind::AnyLocation,
                  return_constraints->input_overrides()[1].requirement.kind());
        EXPECT_EQ(ReturnInstruction::return_code_object_operand_index,
                  return_constraints->input_overrides()[2].operand_index);
        EXPECT_EQ(x(24), return_constraints->input_overrides()[2]
                             .requirement.fixed_location()
                             .reg());
        EXPECT_EQ(ReturnInstruction::return_pc_operand_index,
                  return_constraints->input_overrides()[3].operand_index);
        EXPECT_EQ(x(22), return_constraints->input_overrides()[3]
                             .requirement.fixed_location()
                             .reg());
    }

    TEST(AArch64AllocationConstraints,
         ConstrainsTrustedHandlerNativeCallBoundary)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        std::array<TaggedValueRef, 3> arguments = {
            emplace_constant(builder, entry, Value::from_smi(1)),
            emplace_constant(builder, entry, Value::from_smi(2)),
            emplace_constant(builder, entry, Value::from_smi(3)),
        };
        std::array<TrustedHandlerTarget, 3> targets = {
            erase_trusted_handler_target(trusted_unary_handler),
            erase_trusted_handler_target(trusted_binary_handler),
            erase_trusted_handler_target(trusted_ternary_handler),
        };
        std::array<TrustedHandlerCallInstruction, 3> calls = {
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, std::span(arguments).first<1>(), targets[0]),
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, std::span(arguments).first<2>(), targets[1]),
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, std::span(arguments).first<3>(), targets[2]),
        };
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(calls.back()));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(regalloc::scan_live_ranges(*graph, constraints));

        for(size_t call_index = 0; call_index < calls.size(); ++call_index)
        {
            const InstructionAllocationConstraints *call =
                find_override(constraints, calls[call_index]);
            ASSERT_NE(nullptr, call);
            ASSERT_EQ(call_index + 1, call->input_overrides().size());
            for(size_t argument_index = 0; argument_index <= call_index;
                ++argument_index)
            {
                const ProgramValueUseConstraint &argument =
                    call->input_overrides()[argument_index];
                EXPECT_EQ(
                    TrustedHandlerCallInstruction::arguments_operand_index +
                        argument_index,
                    argument.operand_index);
                EXPECT_EQ(AccessTiming::Early, argument.timing);
                EXPECT_EQ(LocationRequirement::Kind::FixedOperandCopy,
                          argument.requirement.kind());
                EXPECT_EQ(x(static_cast<uint8_t>(argument_index + 1)),
                          argument.requirement.fixed_operand_copy_register());
            }

            ASSERT_TRUE(call->result_override().has_value());
            EXPECT_EQ(AccessTiming::Late, call->result_override()->timing);
            EXPECT_EQ(
                x(0),
                call->result_override()->requirement.fixed_location().reg());

            const RegisterSet &clobbers = call->clobbers();
            EXPECT_EQ(CallLocalSpillPolicy::Allow,
                      call->call_local_spill_policy());
            EXPECT_EQ(37u, clobbers.size());
            EXPECT_FALSE(clobbers.contains(x(0)));
            for(uint8_t number = 1; number <= 15; ++number)
            {
                EXPECT_TRUE(clobbers.contains(x(number)));
            }
            for(uint8_t number: {19, 20, 22, 23, 24, 26, 27, 28})
            {
                EXPECT_FALSE(clobbers.contains(x(number)));
            }
            for(uint8_t number = 0; number <= 7; ++number)
            {
                EXPECT_TRUE(clobbers.contains(v(number)));
            }
            for(uint8_t number = 16; number <= 29; ++number)
            {
                EXPECT_TRUE(clobbers.contains(v(number)));
            }
            EXPECT_FALSE(clobbers.contains(v(8)));
            EXPECT_FALSE(clobbers.contains(v(30)));
            EXPECT_FALSE(clobbers.contains(v(31)));
        }
    }

    TEST(AArch64AllocationConstraints, ConstrainsBoxF64NativeCallBoundary)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(entry);
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(
                entry, TaggedValueRef(parameter));
        BoxF64Instruction box = builder.emplace_instruction<BoxF64Instruction>(
            entry, F64Ref(unbox));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(box));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(regalloc::scan_live_ranges(*graph, constraints));

        const InstructionAllocationConstraints *call =
            find_override(constraints, box);
        ASSERT_NE(nullptr, call);
        ASSERT_EQ(1u, call->input_overrides().size());
        const ProgramValueUseConstraint &source = call->input_overrides()[0];
        EXPECT_EQ(BoxF64Instruction::source_operand_index,
                  source.operand_index);
        EXPECT_EQ(AccessTiming::Early, source.timing);
        EXPECT_EQ(LocationRequirement::Kind::FixedOperandCopy,
                  source.requirement.kind());
        EXPECT_EQ(v(0), source.requirement.fixed_operand_copy_register());

        ASSERT_TRUE(call->result_override().has_value());
        EXPECT_EQ(AccessTiming::Late, call->result_override()->timing);
        EXPECT_EQ(x(0),
                  call->result_override()->requirement.fixed_location().reg());

        const RegisterSet &clobbers = call->clobbers();
        EXPECT_EQ(CallLocalSpillPolicy::Allow, call->call_local_spill_policy());
        EXPECT_EQ(37u, clobbers.size());
        EXPECT_FALSE(clobbers.contains(x(0)));
        for(uint8_t number = 1; number <= 15; ++number)
        {
            EXPECT_TRUE(clobbers.contains(x(number)));
        }
        for(uint8_t number = 0; number <= 7; ++number)
        {
            EXPECT_TRUE(clobbers.contains(v(number)));
        }
        for(uint8_t number = 16; number <= 29; ++number)
        {
            EXPECT_TRUE(clobbers.contains(v(number)));
        }
        EXPECT_FALSE(clobbers.contains(v(8)));
        EXPECT_FALSE(clobbers.contains(v(30)));
        EXPECT_FALSE(clobbers.contains(v(31)));
    }

    TEST(AArch64AllocationConstraints, OmitsOrdinaryInstructionsAndBranches)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *if_true = builder.emplace_block();
        Block *if_false = builder.emplace_block();
        ParameterInstruction condition =
            builder.emplace_parameter<ParameterInstruction>(entry);
        BlockEdge *true_edge = builder.make_block_edge(entry, if_true);
        BlockEdge *false_edge = builder.make_block_edge(entry, if_false);

        TaggedValueRef lhs =
            emplace_constant(builder, entry, Value::from_smi(0b1010));
        TaggedValueRef rhs =
            emplace_constant(builder, entry, Value::from_smi(0b1100));
        AndSMIInstruction and_instruction =
            builder.emplace_instruction<AndSMIInstruction>(entry, lhs, rhs);
        OrrSMIInstruction orr_instruction =
            builder.emplace_instruction<OrrSMIInstruction>(entry, lhs, rhs);
        EorSMIInstruction eor_instruction =
            builder.emplace_instruction<EorSMIInstruction>(entry, lhs, rhs);
        UnboxF64Instruction unbox =
            builder.emplace_instruction<UnboxF64Instruction>(entry, lhs);
        ConditionalBranchInstruction branch =
            builder.emplace_instruction<ConditionalBranchInstruction>(
                entry, TaggedValueRef(condition), true_edge, false_edge);
        BareReturnInstruction true_return =
            builder.emplace_instruction<BareReturnInstruction>(
                if_true, emplace_constant(builder, if_true, Value::True()));
        BareReturnInstruction false_return =
            builder.emplace_instruction<BareReturnInstruction>(
                if_false, emplace_constant(builder, if_false, Value::False()));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);

        EXPECT_EQ(nullptr,
                  find_override(constraints, graph->storage()->instruction(
                                                 lhs.instruction_id())));
        EXPECT_EQ(nullptr,
                  find_override(constraints, graph->storage()->instruction(
                                                 rhs.instruction_id())));
        EXPECT_EQ(nullptr, find_override(constraints, and_instruction));
        EXPECT_EQ(nullptr, find_override(constraints, orr_instruction));
        EXPECT_EQ(nullptr, find_override(constraints, eor_instruction));
        EXPECT_EQ(nullptr, find_override(constraints, unbox));

        EXPECT_EQ(nullptr, find_override(constraints, branch));
        EXPECT_NE(nullptr, find_override(constraints, true_return));
        EXPECT_NE(nullptr, find_override(constraints, false_return));
    }

    TEST(AArch64AllocationConstraints, ObservesSideExitArgumentsLate)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(value)};
        SideExitRegionId region = make_single_argument_region(
            builder, ProgramValueRef(value), BytecodePCOffset{17});
        ResumeInInterpreterWithSideExitInstruction owner =
            builder.emplace_instruction<
                ResumeInInterpreterWithSideExitInstruction>(entry, arguments,
                                                            region);
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        const InstructionAllocationConstraints *owner_override =
            find_override(constraints, owner);
        ASSERT_NE(nullptr, owner_override);
        ASSERT_EQ(arguments.size(), owner_override->input_overrides().size());
        for(size_t index = 0; index < arguments.size(); ++index)
        {
            const ProgramValueUseConstraint &input =
                owner_override->input_overrides()[index];
            EXPECT_EQ(index, input.operand_index);
            EXPECT_EQ(AccessTiming::Late, input.timing);
            EXPECT_EQ(LocationRequirement::Kind::AnyLocation,
                      input.requirement.kind());
        }
    }

    TEST(AArch64AllocationConstraints,
         ObservesInlineTagGuardSideExitArgumentsLate)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(value)};
        SideExitRegionId region = make_single_argument_region(
            builder, ProgramValueRef(value), BytecodePCOffset{17});
        InlineTagGuardWithSideExitInstruction owner =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(value), arguments,
                TaggedValueClass::smi(), region);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(owner));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        const InstructionAllocationConstraints *owner_override =
            find_override(constraints, owner);
        ASSERT_NE(nullptr, owner_override);
        EXPECT_FALSE(owner_override->result_override().has_value());
        ASSERT_EQ(1u, owner_override->input_overrides().size());
        const ProgramValueUseConstraint &argument =
            owner_override->input_overrides()[0];
        EXPECT_EQ(InlineTagGuardWithSideExitInstruction::
                      side_exit_arguments_operand_index,
                  argument.operand_index);
        EXPECT_EQ(AccessTiming::Late, argument.timing);
        EXPECT_EQ(LocationRequirement::Kind::AnyLocation,
                  argument.requirement.kind());
    }

    TEST(AArch64AllocationConstraints, ObservesAddSMISideExitArgumentsLate)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(lhs)};
        SideExitRegionId region = make_single_argument_region(
            builder, ProgramValueRef(lhs), BytecodePCOffset{19});
        AddSMIWithSideExitInstruction owner =
            builder.emplace_instruction<AddSMIWithSideExitInstruction>(
                entry, TaggedValueRef(lhs), TaggedValueRef(rhs), arguments,
                region);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(owner));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        const InstructionAllocationConstraints *owner_override =
            find_override(constraints, owner);
        ASSERT_NE(nullptr, owner_override);
        ASSERT_EQ(1u, owner_override->input_overrides().size());
        const ProgramValueUseConstraint &argument =
            owner_override->input_overrides()[0];
        EXPECT_EQ(
            AddSMIWithSideExitInstruction::side_exit_arguments_operand_index,
            argument.operand_index);
        EXPECT_EQ(AccessTiming::Late, argument.timing);
        EXPECT_EQ(LocationRequirement::Kind::AnyLocation,
                  argument.requirement.kind());
    }

    TEST(AArch64AllocationConstraints, GivesIdentityTestsOneGPRTemporary)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        ParameterInstruction lhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        ParameterInstruction rhs =
            builder.emplace_parameter<ParameterInstruction>(entry);
        IsInstruction is = builder.emplace_instruction<IsInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs));
        IsNotInstruction is_not = builder.emplace_instruction<IsNotInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(is_not));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        for(Instruction instruction:
            {static_cast<Instruction>(is), static_cast<Instruction>(is_not)})
        {
            const InstructionAllocationConstraints *override =
                find_override(constraints, instruction);
            ASSERT_NE(nullptr, override);
            ASSERT_EQ(1u, override->temporaries().size());
            EXPECT_EQ(LocationRequirement::Kind::AnyRegister,
                      override->temporaries().front().requirement.kind());
            EXPECT_EQ(
                RegisterClass::GPR,
                override->temporaries().front().requirement.register_class());
        }
    }

    TEST(AArch64AllocationConstraints,
         InternalBlockParametersUseDefaultConstraints)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        ParameterInstruction argument =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(argument)};
        BlockEdge *edge = builder.make_block_edge(
            entry, exit, std::span<const ProgramValueRef>(arguments));
        UnconditionalBranchInstruction branch =
            builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                        edge);
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(exit);
        BareReturnInstruction return_instruction =
            builder.emplace_instruction<BareReturnInstruction>(
                exit, TaggedValueRef(parameter));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);

        EXPECT_EQ(nullptr, find_override(constraints, parameter));
        EXPECT_EQ(nullptr, find_override(constraints, branch));
        EXPECT_NE(nullptr, find_override(constraints, return_instruction));
    }

    TEST(AArch64AllocationConstraints, TaggedMoveUsesDefaultConstraints)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        MovInstruction move =
            builder.emplace_instruction<MovInstruction>(entry, parameter);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(*graph);
        EXPECT_EQ(nullptr, find_override(constraints, move));
    }

}  // namespace cl::jit
