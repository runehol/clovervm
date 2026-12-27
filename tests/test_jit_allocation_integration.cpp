#include "jit/regalloc/allocator.h"

#include "jit/aarch64_transition.h"
#include "jit/allocation_constraints.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit_allocation_target.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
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

    TEST(JitAllocationDriver, PreservesUnusedReferenceMapIds)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        const auto first = builder.emplace_reference_map();
        const auto second = builder.emplace_reference_map();
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        const ControlFlowGraph *source = builder.finalize();
        const AllocationConstraints constraints(regalloc::test::target, {});

        const auto allocated =
            regalloc::allocate_registers(*source, constraints);
        ASSERT_TRUE(allocated);
        const auto &maps = allocated.value().reference_maps;
        ASSERT_EQ(2u, maps.size());
        EXPECT_TRUE(maps[first.value()].locations.empty());
        EXPECT_TRUE(maps[second.value()].locations.empty());

        const auto result =
            regalloc::allocate_and_materialize(session, *source, constraints);
        ASSERT_TRUE(result);
        const ControlFlowGraph *machine = result.value().graph;
        ASSERT_EQ(2u, machine->reference_map_count());
        ASSERT_EQ(2u, source->reference_map_count());
        for(ReferenceMapId id: {first, second})
        {
            EXPECT_TRUE(machine->reference_map(id).empty());
            EXPECT_TRUE(source->reference_map(id).empty());
        }
    }

    TEST(JitAllocationDriver, BothDiamondArmsReachTheSamePollRoot)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *left = builder.emplace_block();
        Block *right = builder.emplace_block();
        Block *join = builder.emplace_block();
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto merged = builder.emplace_parameter<ParameterInstruction>(join);
        auto *yes = builder.make_block_edge(entry, left);
        auto *no = builder.make_block_edge(entry, right);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), yes, no);
        auto arm = [&](Block *block, Value value) {
            auto result =
                builder.emplace_instruction<ConstInstruction>(block, value);
            std::array args{ProgramValueRef(result)};
            builder.emplace_instruction<UnconditionalBranchInstruction>(
                block, builder.make_block_edge(block, join, args));
            return result;
        };
        auto a = arm(left, Value::True());
        auto b = arm(right, Value::False());
        const ReferenceMapId id = builder.emplace_reference_map();
        auto poll =
            builder.emplace_instruction<PollWithRefMapInstruction>(join, id);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            join, TaggedValueRef(merged));
        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(a, x0),
             fixed_result(b, x1),
             fixed_result(merged, x0),
             {ret, {{0, AccessTiming::Early, fixed(x0)}}}});
        auto allocation = regalloc::allocate_and_materialize(
            session, *builder.finalize(), constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const auto blocks = output.graph->blocks();
        ASSERT_EQ(5u, blocks.size());
        const Block *header = blocks[3];
        const Block *copy = blocks[4];
        EXPECT_EQ(header, blocks[1]->block_successor_edges().front()->target());
        EXPECT_EQ(copy, blocks[2]->block_successor_edges().front()->target());
        ASSERT_EQ(2u, copy->instructions().size());
        expect_register_move(copy->instruction_at(0), x0, x1);
        EXPECT_EQ(header, copy->block_successor_edges().front()->target());
        EXPECT_EQ(poll.id(), header->instruction_at(0).id());
        const auto roots = output.graph->reference_map(id);
        ASSERT_EQ(1u, roots.size());
        EXPECT_EQ(PhysicalLocation::reg(x0), roots.front());
        EXPECT_EQ(ResolvedLocation::reg(x0), output.assignments.input(ret, 0));
    }

    TEST(JitAllocationDriver, BackedgeSwapsRegistersBeforeHeaderPoll)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        builder.set_loop_depth(loop, 1);
        auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        auto b = builder.emplace_parameter<ParameterInstruction>(entry);
        auto first = builder.emplace_parameter<ParameterInstruction>(loop);
        auto second = builder.emplace_parameter<ParameterInstruction>(loop);
        std::array initial{ProgramValueRef(a), ProgramValueRef(b)};
        std::array swapped{ProgramValueRef(second), ProgramValueRef(first)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, loop, initial));
        const ReferenceMapId id = builder.emplace_reference_map();
        auto poll =
            builder.emplace_instruction<PollWithRefMapInstruction>(loop, id);
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            loop, builder.make_block_edge(loop, loop, swapped));
        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(a, x0), fixed_result(b, x1), fixed_result(first, x0),
             fixed_result(second, x1)});
        auto allocation = regalloc::allocate_and_materialize(
            session, *builder.finalize(), constraints);
        ASSERT_TRUE(allocation);
        const auto &graph = *allocation.value().graph;
        const auto blocks = graph.blocks();
        ASSERT_EQ(3u, blocks.size());
        const Block *header = blocks[1];
        const Block *back = blocks[2];
        EXPECT_EQ(header, blocks[0]->block_successor_edges().front()->target());
        EXPECT_EQ(back, header->block_successor_edges().front()->target());
        EXPECT_EQ(header, back->block_successor_edges().front()->target());
        ASSERT_EQ(4u, back->instructions().size());
        const PhysicalRegister saved =
            constraints.target().materialization_scratch().gpr.saved;
        ASSERT_EQ(InstructionKind::RegisterMove,
                  back->instruction_at(0).kind());
        auto save = back->instruction_at(0).as<RegisterMoveInstruction>();
        EXPECT_EQ(saved, save.destination());
        ASSERT_TRUE(save.source() == x0 || save.source() == x1);
        const PhysicalRegister other = save.source() == x0 ? x1 : x0;
        expect_register_move(back->instruction_at(1), save.source(), other);
        expect_register_move(back->instruction_at(2), other, saved);
        EXPECT_EQ(poll.id(), header->instruction_at(0).id());
        const std::array expected{PhysicalLocation::reg(x0),
                                  PhysicalLocation::reg(x1)};
        EXPECT_TRUE(
            std::ranges::is_permutation(graph.reference_map(id), expected));
    }

    TEST(JitAllocationDriver, PollTracksSpilledParameterUntilReload)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto rhs = builder.emplace_parameter<ParameterInstruction>(entry);
        auto lhs = builder.emplace_instruction<ConstInstruction>(
            entry, Value::from_smi(1));
        const ReferenceMapId id = builder.emplace_reference_map();
        auto poll =
            builder.emplace_instruction<PollWithRefMapInstruction>(entry, id);
        auto use = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(lhs), TaggedValueRef(rhs));
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        // The AND inputs occupy both registers across the poll.
        const AllocationConstraints constraints(
            regalloc::test::target,
            {fixed_result(value, x0),
             fixed_result(rhs, x1),
             fixed_result(lhs, x0),
             {use,
              {{0, AccessTiming::Early, fixed(x0)},
               {1, AccessTiming::Early, fixed(x1)}}},
             {ret, {{0, AccessTiming::Early, fixed(x0)}}}});
        auto allocation = regalloc::allocate_and_materialize(
            session, *builder.finalize(), constraints);
        ASSERT_TRUE(allocation);
        const auto &output = allocation.value();
        const Block *block = output.graph->normal_entry_block();
        ASSERT_EQ(6u, block->instructions().size());
        ASSERT_EQ(InstructionKind::RegisterStoreStack,
                  block->instruction_at(0).kind());
        auto store =
            block->instruction_at(0).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(x0, store.source());
        EXPECT_EQ(StackOffset(-8), store.destination());
        EXPECT_EQ(lhs.id(), block->instruction_at(1).id());
        EXPECT_EQ(poll.id(), block->instruction_at(2).id());
        const std::array expected{
            PhysicalLocation::reg(x0), PhysicalLocation::reg(x1),
            PhysicalLocation::stack(output.assignments.frame_layout().unproject(
                store.destination()))};
        EXPECT_TRUE(std::ranges::is_permutation(output.graph->reference_map(id),
                                                expected));
        EXPECT_EQ(use.id(), block->instruction_at(3).id());
        ASSERT_EQ(InstructionKind::RegisterLoadStack,
                  block->instruction_at(4).kind());
        auto load = block->instruction_at(4).as<RegisterLoadStackInstruction>();
        EXPECT_EQ(store.destination(), load.source());
        EXPECT_EQ(ResolvedLocation::reg(load.destination()),
                  output.assignments.input(ret, 0));
    }

    TEST(JitAllocationDriver, LoadsBothPointerArgumentsBeforeReturn)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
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
                        AccessTiming::Early, fixed(x2)}})},
            2);
        auto result =
            regalloc::allocate_and_materialize(session, *graph, constraints);
        ASSERT_TRUE(result);
        const auto &output = result.value();
        const Block *rebuilt = output.graph->normal_entry_block();
        ASSERT_EQ(3u, rebuilt->instructions().size());
        EXPECT_EQ(ret.id(), rebuilt->instruction_at(2).id());
        const auto &assignments = output.assignments;
        EXPECT_EQ(
            ResolvedLocation::reg(x1),
            assignments.input(
                ret, ReturnInstruction::previous_frame_pointer_operand_index));
        EXPECT_EQ(
            ResolvedLocation::reg(x2),
            assignments.input(ret, ReturnInstruction::return_pc_operand_index));
        EXPECT_EQ(ResolvedLocation::stack(StackOffset(32)),
                  assignments.result(fp.id()));
        EXPECT_EQ(ResolvedLocation::stack(StackOffset(40)),
                  assignments.result(pc.id()));
        bool loaded_fp = false;
        bool loaded_pc = false;
        for(size_t i = 0; i < 2; ++i)
        {
            Instruction instruction = rebuilt->instruction_at(i);
            ASSERT_EQ(InstructionKind::RegisterLoadStack, instruction.kind());
            RegisterLoadStackInstruction load =
                instruction.as<RegisterLoadStackInstruction>();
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
        auto builder = GraphBuilder::machine_ssa(session);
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
        EXPECT_EQ(ResolvedLocation::reg(x0),
                  assignments.result(condition.id()));
        EXPECT_EQ(ResolvedLocation::reg(x1), assignments.input(rebuilt, index));
        EXPECT_EQ(ResolvedLocation::reg(x2),
                  assignments.temporary(rebuilt.id(), 0));
    }

    TEST(JitAllocationDriver, SameRecoveryArgumentMovesBetweenExitOwners)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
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
        auto builder = GraphBuilder::machine_ssa(session);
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
        ASSERT_EQ(ResolvedLocation::reg(x0),
                  assignments.result(parameter.id()));
        ASSERT_EQ(ResolvedLocation::reg(x1), assignments.input(guard, 0));
        EXPECT_EQ(ResolvedLocation::reg(x0), assignments.input(ret, 0));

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
        auto builder = GraphBuilder::machine_ssa(session);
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
                LocationRequirement::any_location()}}}},
            1);
        const auto result = regalloc::allocate_registers(graph, constraints);
        ASSERT_TRUE(result);
        const auto &published = result.value();
        using Anchor = regalloc::OccurrenceAnchor;
        EXPECT_EQ(
            published.occurrence_assignments.at(Anchor::result(value.id())),
            incoming);
        EXPECT_EQ(published.occurrence_assignments.at(
                      Anchor::operand(owner.id(), index)),
                  incoming);
        EXPECT_EQ(0u, published.transfer_schedule.point_count());
        EXPECT_EQ(1u, published.frame_layout.incoming_slots());
        EXPECT_EQ(0u, published.frame_layout.spill_slots());
    }
}  // namespace cl::jit
