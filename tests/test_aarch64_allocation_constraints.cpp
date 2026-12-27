#include "jit/aarch64_allocation_constraints.h"

#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit/regalloc/live_range_scanner.h"
#include "jit_managed_call_test_support.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <span>
#include <vector>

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

        void expect_call_clobbers(const InstructionAllocationConstraints &call)
        {
            const auto &clobbers = call.clobbers();
            ASSERT_EQ(37u, clobbers.size());
            size_t index = 0;
            const auto expect = [&](PhysicalRegister reg, AllocationType type) {
                EXPECT_EQ(PhysicalLocation::reg(reg), clobbers[index].location);
                EXPECT_EQ(type, clobbers[index].type);
                ++index;
            };
            for(uint8_t number = 1; number <= 15; ++number)
                expect(x(number), AllocationType::GPR64Raw);
            for(uint8_t number = 0; number <= 7; ++number)
                expect(v(number), AllocationType::SIMD64);
            for(uint8_t number = 16; number <= 29; ++number)
                expect(v(number), AllocationType::SIMD64);
        }

        void expect_mapped_call_boundary(
            const AllocationConstraints &constraints,
            const InstructionAllocationConstraints &boundary)
        {
            ASSERT_TRUE(boundary.result_override());
            EXPECT_EQ(AccessTiming::Late, boundary.result_override()->timing);
            EXPECT_EQ(PhysicalLocation::reg(x(0)),
                      boundary.result_override()->requirement.fixed_location());

            const auto &clobbers = boundary.clobbers();
            size_t expected = 0;
            for(RegisterClass cls: {RegisterClass::GPR, RegisterClass::SIMD})
            {
                for(PhysicalRegister reg:
                    constraints.target().register_class(cls).allocation_order())
                {
                    if(reg == x(0))
                        continue;
                    ++expected;
                    auto found =
                        std::ranges::find(clobbers, PhysicalLocation::reg(reg),
                                          &Clobber::location);
                    ASSERT_NE(clobbers.end(), found);
                    EXPECT_EQ(cls == RegisterClass::GPR
                                  ? AllocationType::GPR64Raw
                                  : AllocationType::SIMD64,
                              found->type);
                }
            }
            for(uint32_t slot = 0; slot < constraints.outgoing_argument_slots();
                ++slot)
            {
                ++expected;
                const auto location = PhysicalLocation::stack(
                    {StackLocationKind::OutgoingCallArgument,
                     static_cast<int32_t>(8 * slot)});
                auto found =
                    std::ranges::find(clobbers, location, &Clobber::location);
                ASSERT_NE(clobbers.end(), found);
                EXPECT_EQ(AllocationType::GPR64Tagged, found->type);
            }
            EXPECT_EQ(expected, clobbers.size());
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
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();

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
        code_object->function_signature.n_parameters = 10;

        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code_object));
        Block *entry = builder.emplace_block();
        std::vector<ParameterInstruction> arguments;
        for(size_t i = 0; i < code_object->function_signature.n_parameters; ++i)
            arguments.push_back(
                builder.emplace_parameter<ParameterInstruction>(entry));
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
                entry, TaggedValueRef(arguments.front()),
                PointerRef(frame_header[0]), TaggedValueRef(frame_header[2]),
                PointerRef(frame_header[3]));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();

        EXPECT_EQ(2u, constraints.incoming_parameter_slots());
        for(size_t i = 0; i < arguments.size(); ++i)
        {
            const auto *argument = find_override(constraints, arguments[i]);
            ASSERT_NE(nullptr, argument);
            ASSERT_TRUE(argument->result_override());
            const auto &result = *argument->result_override();
            EXPECT_EQ(AccessTiming::Late, result.timing);
            const PhysicalLocation expected =
                i < 8 ? PhysicalLocation::reg(x(static_cast<uint8_t>(i)))
                      : PhysicalLocation::stack(
                            {StackLocationKind::IncomingParameter,
                             i == 8 ? 32 : 40});
            EXPECT_EQ(expected, result.requirement.fixed_location());
        }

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
        auto builder = GraphBuilder::machine_ssa(session);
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
        std::array<NoSafepointCallInstruction, 3> calls = {
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, std::span(arguments).first<1>(), targets[0]),
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, std::span(arguments).first<2>(), targets[1]),
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, std::span(arguments).first<3>(), targets[2]),
        };
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(calls.back()));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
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
                EXPECT_EQ(NoSafepointCallInstruction::arguments_operand_index +
                              argument_index,
                          argument.operand_index);
                EXPECT_EQ(AccessTiming::Early, argument.timing);
                ASSERT_EQ(LocationRequirement::Kind::FixedLocation,
                          argument.requirement.kind());
                EXPECT_EQ(x(static_cast<uint8_t>(argument_index + 1)),
                          argument.requirement.fixed_location().reg());
            }

            ASSERT_TRUE(call->result_override().has_value());
            EXPECT_EQ(AccessTiming::Late, call->result_override()->timing);
            EXPECT_EQ(
                x(0),
                call->result_override()->requirement.fixed_location().reg());

            expect_call_clobbers(*call);
        }
    }

    TEST(AArch64AllocationConstraints, MappedNativeCallReservesEveryRegister)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(value)};
        auto call =
            builder.emplace_instruction<NativeCallWithRefMapInstruction>(
                entry, args,
                erase_trusted_handler_target(trusted_unary_handler),
                builder.emplace_reference_map());
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        const auto &graph = *builder.finalize();
        auto result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(result);
        const auto &constraints = result.value();
        ASSERT_TRUE(regalloc::scan_live_ranges(graph, constraints));
        const auto *boundary = find_override(constraints, call);
        ASSERT_NE(nullptr, boundary);
        ASSERT_EQ(1u, boundary->input_overrides().size());
        const auto &argument = boundary->input_overrides().front();
        EXPECT_EQ(AccessTiming::Early, argument.timing);
        EXPECT_EQ(PhysicalLocation::reg(x(1)),
                  argument.requirement.fixed_location());
        expect_mapped_call_boundary(constraints, *boundary);
    }

    TEST(AArch64AllocationConstraints,
         AssignsManagedArgumentsIndependentlyOfClosure)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef closure(
            builder.emplace_parameter<ParameterInstruction>(entry));
        std::vector<TaggedValueRef> arguments;
        for(int i = 0; i < 11; ++i)
            arguments.push_back(
                emplace_constant(builder, entry, Value::from_smi(i)));
        auto poll = builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, builder.emplace_reference_map());
        const auto handler =
            erase_trusted_handler_target(trusted_unary_handler);
        const auto unary = std::span(arguments).first<1>();
        auto native =
            builder.emplace_instruction<NativeCallWithRefMapInstruction>(
                entry, unary, handler, builder.emplace_reference_map());
        auto non_collecting =
            builder.emplace_instruction<NoSafepointCallInstruction>(
                entry, unary, handler);
        std::vector<Instruction> calls;
        for(size_t arity: {0u, 1u, 8u, 9u, 11u, 10u})
        {
            auto args = std::span(arguments).first(arity);
            calls.push_back(
                builder.emplace_instruction<ManagedCallWithRefMapInstruction>(
                    entry, args, target.get(), BytecodePCOffset{7},
                    builder.emplace_reference_map()));
            calls.push_back(builder.emplace_instruction<
                            ManagedClosureCallWithRefMapInstruction>(
                entry, closure, args, target.get(), BytecodePCOffset{9},
                builder.emplace_reference_map()));
        }
        builder.emplace_instruction<BareReturnInstruction>(entry, closure);
        const auto &graph = *builder.finalize();
        auto result = make_aarch64_allocation_constraints(graph);
        ASSERT_TRUE(result);
        const auto &constraints = result.value();
        EXPECT_EQ(0u, constraints.incoming_parameter_slots());
        EXPECT_EQ(3u, constraints.outgoing_argument_slots());
        const auto *mapped = find_override(constraints, native);
        ASSERT_NE(nullptr, mapped);
        expect_mapped_call_boundary(constraints, *mapped);
        const auto *platform = find_override(constraints, non_collecting);
        ASSERT_NE(nullptr, platform);
        expect_call_clobbers(*platform);
        const auto *poll_constraints = find_override(constraints, poll);
        EXPECT_TRUE(!poll_constraints || poll_constraints->clobbers().empty());
        ASSERT_TRUE(regalloc::scan_live_ranges(graph, constraints));
        for(Instruction call: calls)
        {
            SCOPED_TRACE(call.id().value());
            const auto *boundary = find_override(constraints, call);
            ASSERT_NE(nullptr, boundary);
            const auto &inputs = boundary->input_overrides();
            ASSERT_EQ(call.operand_count(), inputs.size());
            const bool has_closure =
                call.kind() == InstructionKind::ManagedClosureCallWithRefMap;
            const size_t first = has_closure ? 1 : 0;
            for(size_t i = 0; i < inputs.size(); ++i)
            {
                const auto &input = inputs[i];
                EXPECT_EQ(i, input.operand_index);
                EXPECT_EQ(AccessTiming::Early, input.timing);
                ASSERT_EQ(LocationRequirement::Kind::FixedLocation,
                          input.requirement.kind());
                const auto location = input.requirement.fixed_location();
                if(i < first)
                    EXPECT_EQ(PhysicalLocation::reg(x(20)), location);
                else if(i - first < 8)
                    EXPECT_EQ(PhysicalLocation::reg(
                                  x(static_cast<uint8_t>(i - first))),
                              location);
                else
                    EXPECT_EQ(PhysicalLocation::stack(
                                  {StackLocationKind::OutgoingCallArgument,
                                   static_cast<int32_t>(8 * (i - first - 8))}),
                              location);
            }
            expect_mapped_call_boundary(constraints, *boundary);
        }
    }

    TEST(AArch64AllocationConstraints, ConstrainsBoxF64StubBoundary)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        ASSERT_TRUE(regalloc::scan_live_ranges(*graph, constraints));

        const InstructionAllocationConstraints *call =
            find_override(constraints, box);
        ASSERT_NE(nullptr, call);
        ASSERT_EQ(1u, call->input_overrides().size());
        const ProgramValueUseConstraint &source = call->input_overrides()[0];
        EXPECT_EQ(BoxF64Instruction::source_operand_index,
                  source.operand_index);
        EXPECT_EQ(AccessTiming::Early, source.timing);
        ASSERT_EQ(LocationRequirement::Kind::FixedLocation,
                  source.requirement.kind());
        EXPECT_EQ(v(0), source.requirement.fixed_location().reg());

        ASSERT_TRUE(call->result_override().has_value());
        EXPECT_EQ(AccessTiming::Late, call->result_override()->timing);
        EXPECT_EQ(x(0),
                  call->result_override()->requirement.fixed_location().reg());

        EXPECT_EQ(0u, call->clobbers().size());
    }

    TEST(AArch64AllocationConstraints, OmitsOrdinaryInstructionsAndBranches)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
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
        auto poll = builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, builder.emplace_reference_map());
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();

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

        EXPECT_EQ(nullptr, find_override(constraints, poll));
        EXPECT_EQ(nullptr, find_override(constraints, branch));
        EXPECT_NE(nullptr, find_override(constraints, true_return));
        EXPECT_NE(nullptr, find_override(constraints, false_return));
    }

    TEST(AArch64AllocationConstraints, ObservesSideExitArgumentsLate)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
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
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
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
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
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
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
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
        auto builder = GraphBuilder::machine_ssa(session);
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

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();

        EXPECT_EQ(nullptr, find_override(constraints, parameter));
        EXPECT_EQ(nullptr, find_override(constraints, branch));
        EXPECT_NE(nullptr, find_override(constraints, return_instruction));
    }

    TEST(AArch64AllocationConstraints, TaggedMoveUsesDefaultConstraints)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef parameter(
            builder.emplace_parameter<ParameterInstruction>(entry));
        MovInstruction move =
            builder.emplace_instruction<MovInstruction>(entry, parameter);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(move));
        ControlFlowGraph *graph = builder.finalize();

        auto constraints_result = make_aarch64_allocation_constraints(*graph);
        ASSERT_TRUE(constraints_result);
        const AllocationConstraints &constraints = constraints_result.value();
        EXPECT_EQ(nullptr, find_override(constraints, move));
    }

}  // namespace cl::jit
