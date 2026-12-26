#include "jit/regalloc/allocator.h"

#include "jit/aarch64_transition.h"
#include "jit/allocation_constraints.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit_allocation_target.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <optional>

namespace cl::jit
{
    namespace
    {
        constexpr PhysicalRegister x0(RegisterClass::GPR, 0);
        constexpr PhysicalRegister x1(RegisterClass::GPR, 1);
        constexpr PhysicalRegister x2(RegisterClass::GPR, 2);

        LocationRequirement fixed(PhysicalRegister reg)
        {
            return LocationRequirement::fixed(PhysicalLocation::reg(reg));
        }

        InstructionAllocationConstraints fixed_result(Instruction instruction,
                                                      PhysicalRegister reg)
        {
            return {instruction,
                    {},
                    ResultConstraint{AccessTiming::Late, fixed(reg)}};
        }

        SideExitRegionId recovery_region(GraphBuilder &builder)
        {
            const auto captured =
                builder.make_instruction<ParameterInstruction>();
            std::array values{ProgramValueRef(captured)};
            const auto exit =
                builder.make_instruction<ExitToInterpreterInstruction>(
                    values, BytecodePCOffset{9});
            std::array params{captured.id()};
            std::array body{exit.id()};
            return builder.make_side_exit_region(params, body)->id();
        }

        void expect_register_move(Instruction instruction,
                                  PhysicalRegister destination,
                                  PhysicalRegister source)
        {
            ASSERT_EQ(InstructionKind::RegisterMove, instruction.kind());
            auto move = instruction.as<RegisterMoveInstruction>();
            EXPECT_EQ(destination, move.destination());
            EXPECT_EQ(source, move.source());
        }

    }  // namespace

    TEST(JitAllocationDriver, LoadsBothPointerArgumentsBeforeReturn)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto fp = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto pc = builder.emplace_parameter<ParameterPointerInstruction>(entry);
        auto ret = builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(value), PointerRef(fp), TaggedValueRef(value),
            PointerRef(pc));
        ControlFlowGraph *graph = builder.finalize();

        constexpr StackLocation fp_slot(StackLocationKind::IncomingParameter,
                                        32);
        constexpr StackLocation pc_slot(StackLocationKind::IncomingParameter,
                                        40);
        auto from_stack = [](Instruction parameter, StackLocation slot) {
            return InstructionAllocationConstraints(
                parameter, {},
                ResultConstraint{
                    AccessTiming::Late,
                    LocationRequirement::fixed(PhysicalLocation::stack(slot))});
        };
        // Allow a register per operand even when two operands share a value.
        constexpr auto gpr = RegisterClass::GPR;
        constexpr std::array registers{x0, x1, x2, PhysicalRegister(gpr, 3)};
        const AllocationTarget target(
            {gpr, registers, {{gpr, 16}, {gpr, 17}}},
            regalloc::test::target.register_class(RegisterClass::SIMD));
        const AllocationConstraints constraints(
            target,
            {fixed_result(value, x0), from_stack(fp, fp_slot),
             from_stack(pc, pc_slot),
             InstructionAllocationConstraints(
                 ret, {{ReturnInstruction::previous_frame_pointer_operand_index,
                        AccessTiming::Early, fixed(x1)},
                       {ReturnInstruction::return_pc_operand_index,
                        AccessTiming::Early, fixed(x2)}})});
        auto result =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(3u, rebuilt->instructions().size());
        EXPECT_EQ(ret.id(), rebuilt->instruction_at(2).id());
        const auto &assignments = output.assignments;
        EXPECT_EQ(
            PhysicalLocation::reg(x1),
            assignments.input(
                ret, ReturnInstruction::previous_frame_pointer_operand_index));
        EXPECT_EQ(
            PhysicalLocation::reg(x2),
            assignments.input(ret, ReturnInstruction::return_pc_operand_index));
        bool loaded_fp = false;
        bool loaded_pc = false;
        for(size_t i = 0; i < 2; ++i)
        {
            Instruction instruction = rebuilt->instruction_at(i);
            ASSERT_EQ(InstructionKind::RegisterLoadStack, instruction.kind());
            RegisterLoadStackInstruction load =
                instruction.as<RegisterLoadStackInstruction>();
            EXPECT_EQ(StackLocationKind::IncomingParameter,
                      load.source().kind());
            loaded_fp |= load.source().byte_offset() == fp_slot.byte_offset() &&
                         load.destination() == x1;
            loaded_pc |= load.source().byte_offset() == pc_slot.byte_offset() &&
                         load.destination() == x2;
        }
        EXPECT_TRUE(loaded_fp);
        EXPECT_TRUE(loaded_pc);
    }

    TEST(JitAllocationDriver, RebuiltBranchUsesOriginalOperandAndTemporary)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto *target = builder.emplace_block();
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto *yes = builder.make_block_edge(entry, target);
        auto *no = builder.make_block_edge(entry, target);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), yes, no);
        TaggedValueRef value(builder.emplace_instruction<ConstInstruction>(
            target, Value::from_smi(1)));
        builder.emplace_instruction<BareReturnInstruction>(target, value);
        auto *graph = builder.finalize();

        constexpr auto index =
            ConditionalBranchInstruction::condition_operand_index;
        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(condition, x0),
             InstructionAllocationConstraints(
                 branch, {{index, AccessTiming::Early, fixed(x1)}},
                 std::nullopt, {TemporaryConstraint(fixed(x2))})});
        auto result =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        auto *block = output.graph->normal_entry_block();
        auto rebuilt =
            block->instruction_at(block->instruction_ids().size() - 1);
        ASSERT_EQ(InstructionKind::ConditionalBranch, rebuilt.kind());
        ASSERT_NE(branch.id(), rebuilt.id());
        const auto &assignments = output.assignments;
        EXPECT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(condition.id()));
        EXPECT_EQ(PhysicalLocation::reg(x1), assignments.input(rebuilt, index));
        EXPECT_EQ(PhysicalLocation::reg(x2),
                  assignments.temporary(rebuilt.id(), 0));
    }

    TEST(JitAllocationDriver, SameRecoveryArgumentMovesBetweenExitOwners)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto region = recovery_region(builder);
        std::array args{ProgramValueRef(value)};
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(value), args, TaggedValueClass::smi(),
                region);
        auto resume = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, args, region);
        auto *graph = builder.finalize();
        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(value, x0),
             InstructionAllocationConstraints(
                 guard, {{guard.side_exit_arguments_operand_index,
                          AccessTiming::Late, fixed(x0)}}),
             InstructionAllocationConstraints(
                 resume, {{resume.side_exit_arguments_operand_index,
                           AccessTiming::Late, fixed(x1)}})});
        auto result =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const auto &assignments = output.assignments;
        auto table =
            build_aarch64_side_exit_bindings(*output.graph, assignments);
        ASSERT_EQ(2u, table.bindings().size());
        EXPECT_EQ(
            (SideExitBinding{region, {TransitionLocation::register_file(0)}}),
            table[table.binding_for(guard.id())]);
        EXPECT_EQ(
            (SideExitBinding{region, {TransitionLocation::register_file(1)}}),
            table[table.binding_for(resume.id())]);
    }

    TEST(JitAllocationDriver, ForwardedDefinitionAcrossTwoSplits)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto region = recovery_region(builder);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(parameter)};
        auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(parameter), arguments,
                TaggedValueClass::smi(), region);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(guard));
        auto *graph = builder.finalize();

        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(parameter, x0),
             {guard, {{0, AccessTiming::Early, fixed(x1)}}},
             {ret, {{0, AccessTiming::Early, fixed(x0)}}}});
        auto result =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const auto &assignments = output.assignments;
        ASSERT_EQ(PhysicalLocation::reg(x0),
                  assignments.result(parameter.id()));
        ASSERT_EQ(PhysicalLocation::reg(x1), assignments.input(guard, 0));
        EXPECT_EQ(PhysicalLocation::reg(x0), assignments.input(ret, 0));

        auto *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(4u, rebuilt->instruction_ids().size());
        expect_register_move(rebuilt->instruction_at(0), x1, x0);
        EXPECT_EQ(guard.id(), rebuilt->instruction_ids()[1]);
        expect_register_move(rebuilt->instruction_at(2), x0, x1);
        EXPECT_EQ(ret.id(), rebuilt->instruction_ids()[3]);
        EXPECT_EQ(guard.id(), ret.return_value().instruction_id());
    }

    TEST(JitAllocationDriver,
         LocationIndependentSideExitUseStaysInFixedStackLocation)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{ProgramValueRef(value)};
        const auto owner = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(
            entry, args, recovery_region(builder));
        const auto &graph = *builder.finalize();

        const PhysicalLocation incoming =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 32});
        constexpr auto index = ResumeInInterpreterWithSideExitInstruction::
            side_exit_arguments_operand_index;
        const AllocationConstraints constraints(
            regalloc::test::target,
            {{value,
              {},
              ResultConstraint{AccessTiming::Late,
                               LocationRequirement::fixed(incoming)}},
             {owner,
              {{index, AccessTiming::Late,
                LocationRequirement::any_location()}}}});
        const auto result = regalloc::allocate_registers(graph, constraints);
        ASSERT_TRUE(result);
        const auto &published = result.value();
        using Anchor = regalloc::OccurrenceAnchor;
        EXPECT_TRUE(
            published.occurrence_assignments.at(Anchor::result(value.id()))
                .exactly_matches(incoming));
        EXPECT_TRUE(published.occurrence_assignments
                        .at(Anchor::operand(owner.id(), index))
                        .exactly_matches(incoming));
        EXPECT_EQ(0u, published.transfer_schedule.point_count());
        EXPECT_EQ(0u, published.managed_frame_spill_extent);
    }
}  // namespace cl::jit
