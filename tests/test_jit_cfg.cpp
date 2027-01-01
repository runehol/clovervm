#include "jit/cfg_verifier.h"
#include "jit/compilation_session.h"
#include "jit/control_flow_graph.h"
#include "jit/graph_builder.h"
#include "jit/graph_queries.h"
#include "jit/instruction.h"
#include "jit/use_lists.h"
#include "jit_managed_call_test_support.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        TaggedValueRef emplace_constant(GraphBuilder &builder, Block *block,
                                        Value value)
        {
            return TaggedValueRef(
                builder.emplace_instruction<ConstInstruction>(block, value));
        }

        void expect_invalid_with(GraphBuilder &builder, const std::string &text)
        {
            EXPECT_DEATH(builder.finalize(), text);
        }

    }  // namespace

    TEST(JitCfg, ReferenceMapsBelongToEachGraph)
    {
        CompilationSession session{test::compiler_thread()};
        const auto finish = [](GraphBuilder &builder) {
            Block *entry = builder.emplace_block();
            auto value = builder.emplace_parameter<ParameterInstruction>(entry);
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(value));
            return builder.finalize();
        };

        auto core = GraphBuilder::core(session);
        EXPECT_EQ(0u, finish(core)->reference_map_count());

        auto ssa = GraphBuilder::machine_ssa(session);
        const ReferenceMapId first = ssa.emplace_reference_map();
        const ReferenceMapId second = ssa.emplace_reference_map();
        EXPECT_EQ(ReferenceMapId(0), first);
        EXPECT_EQ(ReferenceMapId(1), second);
        const ControlFlowGraph *source = finish(ssa);
        ASSERT_EQ(2u, source->reference_map_count());

        const auto spill = ResolvedLocation::stack(StackOffset(-8));
        std::vector<ReferenceMap> maps(source->reference_map_count());
        maps[second.value()].locations.push_back(spill);
        auto machine = GraphBuilder::machine(session, std::move(maps));
        const ControlFlowGraph *output = finish(machine);
        ASSERT_EQ(2u, output->reference_map_count());
        EXPECT_TRUE(output->reference_map(first).empty());
        ASSERT_EQ(1u, output->reference_map(second).size());
        EXPECT_EQ(spill, output->reference_map(second).front());
        EXPECT_TRUE(source->reference_map(first).empty());
        EXPECT_TRUE(source->reference_map(second).empty());

        auto other = GraphBuilder::machine_ssa(session);
        EXPECT_EQ(first, other.emplace_reference_map());
        EXPECT_EQ(1u, finish(other)->reference_map_count());
    }

    TEST(JitCfg, OnlyMachineSSABuildersAppendReferenceMaps)
    {
        CompilationSession session{test::compiler_thread()};
        auto core = GraphBuilder::core(session);
        auto machine = GraphBuilder::machine(session, {});
        EXPECT_DEATH((void)core.emplace_reference_map(), "only MachineSSA");
        EXPECT_DEATH((void)machine.emplace_reference_map(), "only MachineSSA");
    }

    TEST(JitCfg, ConditionalBranchExposesSemanticAndGenericEdges)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        builder.emplace_n_blocks(2);
        ASSERT_EQ(2u, builder.block_count());
        Block *entry = builder.block_at(0);
        Block *join = builder.block_at(1);
        BlockEdge *true_edge = builder.make_block_edge(entry, join);
        BlockEdge *false_edge = builder.make_block_edge(entry, join);
        Instruction branch_instruction =
            builder.make_instruction<ConditionalBranchInstruction>(
                emplace_constant(builder, entry, Value::True()), true_edge,
                false_edge);
        builder.append_instruction(entry, branch_instruction);
        builder.emplace_instruction<BareReturnInstruction>(
            join, emplace_constant(builder, join, Value::None()));

        TerminatorInstruction::BlockSuccessorEdges successors =
            entry->block_successor_edges();
        ASSERT_EQ(2u, successors.size());
        EXPECT_EQ(true_edge, successors[0]);
        EXPECT_EQ(false_edge, successors[1]);

        ControlFlowGraph *graph = builder.finalize();
        ASSERT_EQ(2u, join->predecessor_edges().size());
        EXPECT_EQ(true_edge, join->predecessor_edges()[0]);
        EXPECT_EQ(false_edge, join->predecessor_edges()[1]);
        EXPECT_EQ(entry, graph->normal_entry_block());
        ASSERT_EQ(2u, graph->blocks().size());
        EXPECT_EQ(entry, graph->blocks()[0]);
        EXPECT_EQ(join, graph->blocks()[1]);
        EXPECT_TRUE(graph->is_published());
        EXPECT_EQ(IRLevel::Core, graph->ir_level());
    }

    TEST(JitCfg, EntryQueriesPartitionNormalAndExceptionEntries)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *normal = builder.emplace_block();
        Block *first_exception = builder.emplace_block();
        Block *ordinary = builder.emplace_block();
        Block *second_exception = builder.emplace_block();

        builder.register_exception_entry_block(first_exception);
        builder.register_exception_entry_block(second_exception);
        for(Block *block: {normal, first_exception, ordinary, second_exception})
        {
            builder.emplace_instruction<BareReturnInstruction>(
                block, emplace_constant(builder, block, Value::None()));
        }

        ControlFlowGraph *graph = builder.finalize();
        EXPECT_EQ(normal, graph->normal_entry_block());

        std::span<Block *const> exception_entries =
            graph->exception_entry_blocks();
        ASSERT_EQ(2u, exception_entries.size());
        EXPECT_EQ(first_exception, exception_entries[0]);
        EXPECT_EQ(second_exception, exception_entries[1]);

        std::span<Block *const> entries = graph->entry_blocks();
        ASSERT_EQ(3u, entries.size());
        EXPECT_EQ(normal, entries[0]);
        EXPECT_EQ(first_exception, entries[1]);
        EXPECT_EQ(second_exception, entries[2]);
        EXPECT_EQ(entries.end(),
                  std::find(entries.begin(), entries.end(), ordinary));
    }

    TEST(JitCfg, RejectsInstructionsOutsideDeclaredIRLevel)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>{}, BytecodePCOffset{0}));
        builder.emplace_instruction<ResumeInInterpreterInstruction>(entry,
                                                                    snapshot);

        expect_invalid_with(builder, "is not legal in MachineSSA IR");
    }

    TEST(JitCfg, MachineAllowsIdentityRegisterMove)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        PhysicalRegister reg(RegisterClass::GPR, 1);
        builder.emplace_instruction<RegisterMoveInstruction>(entry, reg, reg);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        EXPECT_TRUE(builder.finalize()->is_published());
    }

    TEST(JitCfgVerifier, RejectsPollWithOutOfRangeMapEvenWithoutRoots)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_reference_map();
        builder.emplace_instruction<PollWithRefMapInstruction>(
            entry, ReferenceMapId(1));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        expect_invalid_with(builder, "out-of-range reference map ID");
    }

    TEST(JitCfgVerifier, RejectsTwoPollsSharingAnEmptyMapAcrossBlocks)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder =
            GraphBuilder::machine(session, std::vector<ReferenceMap>(1));
        Block *entry = builder.emplace_block();
        Block *handler = builder.emplace_block();
        builder.register_exception_entry_block(handler);
        for(Block *block: {entry, handler})
        {
            auto value = builder.emplace_parameter<ParameterInstruction>(block);
            builder.emplace_instruction<PollWithRefMapInstruction>(
                block, ReferenceMapId(0));
            builder.emplace_instruction<BareReturnInstruction>(
                block, TaggedValueRef(value));
        }
        expect_invalid_with(builder, "reference map rm0 has multiple owners");
    }

    TEST(JitCfgVerifier, RejectsIllegalAndDuplicatePollRoots)
    {
        CompilationSession session{test::compiler_thread()};
        const auto check = [&](std::vector<ResolvedLocation> roots,
                               const char *message) {
            auto builder = GraphBuilder::machine(
                session, {ReferenceMap{std::move(roots)}});
            Block *entry = builder.emplace_block();
            auto value = builder.emplace_parameter<ParameterInstruction>(entry);
            builder.emplace_instruction<PollWithRefMapInstruction>(
                entry, ReferenceMapId(0));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(value));
            expect_invalid_with(builder, message);
        };
        const auto gpr = ResolvedLocation::reg({RegisterClass::GPR, 1});
        const auto spill = ResolvedLocation::stack(StackOffset(-8));
        check({gpr, spill, gpr}, "duplicate reference map location");
        check({spill, spill}, "duplicate reference map location");
        check({ResolvedLocation::reg({RegisterClass::SIMD, 1})},
              "illegal reference map location");
    }

    TEST(JitCfgVerifier, ChecksStackAreasBeforeProjection)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        const auto poll = builder.emplace_reference_map();
        const auto call = builder.emplace_reference_map();
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<PollWithRefMapInstruction>(entry, poll);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        test_support::build_mapped_call_block(
            builder, InstructionKind::DirectManagedCallWithRefMap, target.get(),
            call);
        const auto *graph = builder.finalize();
        std::array<UnresolvedReferenceMap, 2> maps;
        const auto outgoing = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, 0});
        maps[poll.value()].locations = {
            PhysicalLocation::stack({StackLocationKind::FrameHeader, 16})};
        EXPECT_FALSE(verify_reference_map_areas(*graph, maps).valid);
        maps[poll.value()].locations = {outgoing};
        EXPECT_TRUE(verify_reference_map_areas(*graph, maps).valid);
        maps[call.value()].locations = {outgoing};
        EXPECT_FALSE(verify_reference_map_areas(*graph, maps).valid);
    }

    TEST(JitCfgVerifier, ManagedCallsRequireSurvivingStackRoots)
    {
        StackHeapRoot<JitCodeObject> target =
            test_support::make_compiled_target(test::compiler_thread());
        CompilationSession session{test::compiler_thread()};
        const auto check = [&](InstructionKind kind, ResolvedLocation root) {
            auto builder =
                GraphBuilder::machine(session, {ReferenceMap{{root}}});
            test_support::build_mapped_call_block(builder, kind, target.get(),
                                                  ReferenceMapId(0));
            if(root.is_register())
                expect_invalid_with(builder, "illegal reference map location");
            else
                EXPECT_NE(nullptr, builder.finalize());
        };
        for(auto kind: {InstructionKind::DirectManagedCallWithRefMap,
                        InstructionKind::IndirectManagedCallWithRefMap})
        {
            check(kind, ResolvedLocation::reg({RegisterClass::GPR, 1}));

            check(kind, ResolvedLocation::stack(StackOffset(-8)));
        }
    }

    TEST(JitCfgVerifier, RejectsSafepointsInsideSideExitRegions)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        auto poll = builder.make_instruction<PollWithRefMapInstruction>(
            builder.emplace_reference_map());
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            std::span<const ProgramValueRef>{}, BytecodePCOffset{0});
        std::array body{poll.id(), exit.id()};
        auto *region = builder.make_side_exit_region({}, body);
        builder.emplace_instruction<ResumeInInterpreterWithSideExitInstruction>(
            entry, std::span<const ProgramValueRef>{}, region->id());
        expect_invalid_with(builder,
                            "may enter a safepoint in side-exit region");
    }

    TEST(JitCfgVerifier, MachineRejectsCrossClassRegisterMove)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<RegisterMoveInstruction>(
            entry, PhysicalRegister(RegisterClass::GPR, 0),
            PhysicalRegister(RegisterClass::SIMD, 0));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        expect_invalid_with(builder, "moves between register classes");
    }

    TEST(JitCfgVerifier, MachineCopiesAreIllegalInMachineSSAAndSideExitRegions)
    {
        CompilationSession session{test::compiler_thread()};
        auto factory = GraphBuilder::machine(session, {});
        PhysicalRegister reg(RegisterClass::GPR, 0);
        StackOffset stack(-1);
        std::array<Instruction, 3> copies{
            factory.make_instruction<RegisterMoveInstruction>(
                reg, PhysicalRegister(RegisterClass::GPR, 1)),
            factory.make_instruction<RegisterLoadStackInstruction>(stack, reg),
            factory.make_instruction<RegisterStoreStackInstruction>(stack,
                                                                    reg)};
        for(Instruction copy: copies)
        {
            auto ssa = GraphBuilder::machine_ssa(session);
            Block *source = ssa.emplace_block();
            auto value = ssa.emplace_parameter<ParameterInstruction>(source);
            ssa.append_instruction(source, copy);
            ssa.emplace_instruction<BareReturnInstruction>(
                source, TaggedValueRef(value));
            expect_invalid_with(ssa, "is not legal in MachineSSA IR");

            auto machine = GraphBuilder::machine(session, {});
            Block *entry = machine.emplace_block();
            auto exit = machine.make_instruction<ExitToInterpreterInstruction>(
                std::span<const ProgramValueRef>{}, BytecodePCOffset{0});
            std::array body{copy.id(), exit.id()};
            auto *region = machine.make_side_exit_region({}, body);
            machine.emplace_instruction<
                ResumeInInterpreterWithSideExitInstruction>(
                entry, std::span<const ProgramValueRef>{}, region->id());
            expect_invalid_with(machine, "is not legal in MachineSSA IR");
        }
    }

    TEST(JitCfg, MachineEdgesReachRetainedParametersDirectlyAndViaHelper)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        Block *helper = builder.emplace_block();
        auto condition = emplace_constant(builder, entry, Value::True());
        std::array arguments{ProgramValueRef(condition)};
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, condition, builder.make_block_edge(entry, target, arguments),
            builder.make_block_edge(entry, helper, arguments));
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            helper, builder.make_block_edge(helper, target));
        auto parameter =
            builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(parameter));

        auto *graph = builder.finalize();
        EXPECT_TRUE(graph->is_published());
        EXPECT_EQ(IRLevel::Machine, graph->ir_level());
        EXPECT_EQ(2u, target->predecessor_edges().size());
    }

    TEST(JitCfgVerifier, MachineRejectsEdgeArgumentOutsideSourceBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto parameter =
            builder.emplace_parameter<ParameterInstruction>(target);
        std::array arguments{ProgramValueRef(parameter)};
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, target, arguments));
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(parameter));

        expect_invalid_with(builder, "outside its source block");
    }

    TEST(JitCfgVerifier, MachineSSAStillRequiresArgumentsForParameters)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, builder.make_block_edge(entry, target));
        auto parameter =
            builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(parameter));

        expect_invalid_with(builder, "supplies 0 arguments for 1 target");
    }

    TEST(JitCfgVerifier, MachineRejectsIncompatibleOperandRepresentation)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine(session, {});
        Block *entry = builder.emplace_block();
        auto parameter =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        // Bypass the typed constructor to exercise verification of a malformed
        // use.
        auto wrong =
            decode_instruction_operand<OperandClass::ProgramValue,
                                       ValueRepresentation::TaggedValue>(
                parameter.id().value());
        builder.emplace_instruction<BareReturnInstruction>(entry, wrong);

        expect_invalid_with(builder, "incompatible representation");
    }

    TEST(JitCfg, MachineReusesMachineSSASideExitWithBoxF64)
    {
        CompilationSession session{test::compiler_thread()};
        auto machine_ssa = GraphBuilder::machine_ssa(session);
        Block *entry = machine_ssa.emplace_block();
        auto source =
            machine_ssa.emplace_parameter<ParameterF64Instruction>(entry);
        auto parameter =
            machine_ssa.make_instruction<ParameterF64Instruction>();
        auto box =
            machine_ssa.make_instruction<BoxF64Instruction>(F64Ref(parameter));
        std::array captured{ProgramValueRef(box)};
        auto exit = machine_ssa.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{7});
        std::array parameters{parameter.id()};
        std::array instructions{box.id(), exit.id()};
        auto *region =
            machine_ssa.make_side_exit_region(parameters, instructions);
        std::array arguments{ProgramValueRef(source)};
        auto owner = machine_ssa.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(entry, arguments,
                                                        region->id());
        machine_ssa.finalize();

        auto machine = GraphBuilder::machine(session, {});
        Block *rebuilt = machine.emplace_block();
        machine.append_parameter(rebuilt, source);
        machine.append_instruction(rebuilt, owner);
        auto *graph = machine.finalize();
        EXPECT_EQ(region, &graph->storage()->side_exit_region(
                              owner.side_exit_region()));
    }

    TEST(JitCfg, ExplicitUnconditionalBranchAndReturnFormValidGraph)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        EXPECT_EQ(0u, entry->loop_depth());
        EXPECT_EQ(0u, exit->loop_depth());
        builder.set_loop_depth(exit, 2);
        BlockEdge *edge = builder.make_block_edge(entry, exit);
        Instruction branch_instruction =
            builder.make_instruction<UnconditionalBranchInstruction>(edge);
        Instruction return_instruction =
            builder.make_instruction<BareReturnInstruction>(
                emplace_constant(builder, exit, Value::None()));
        builder.append_instruction(entry, branch_instruction);
        builder.append_instruction(exit, return_instruction);

        TerminatorInstruction::BlockSuccessorEdges successors =
            entry->block_successor_edges();
        ASSERT_EQ(1u, successors.size());
        EXPECT_EQ(edge, successors[0]);
        EXPECT_TRUE(exit->block_successor_edges().empty());
        EXPECT_EQ(InstructionKind::BareReturn, return_instruction.kind());
        ControlFlowGraph *graph = builder.finalize();
        EXPECT_TRUE(graph->is_published());
        EXPECT_EQ(0u, graph->blocks()[0]->loop_depth());
        EXPECT_EQ(2u, graph->blocks()[1]->loop_depth());
    }

    TEST(JitCfg, ResumeInInterpreterTerminatesItsBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        SnapshotRef snapshot(builder.emplace_instruction<SnapshotInstruction>(
            entry, std::span<const ProgramValueRef>{}, BytecodePCOffset{7}));
        ResumeInInterpreterInstruction resume =
            builder.emplace_instruction<ResumeInInterpreterInstruction>(
                entry, snapshot);
        EXPECT_TRUE(resume.is_block_terminator());
        ControlFlowGraph *graph = builder.finalize();
        EXPECT_TRUE(graph->is_published());
        EXPECT_EQ(2u, entry->instructions().size());
    }

    TEST(JitCfg, OwnsSideExitRegionAndBindingArguments)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef source = emplace_constant(builder, entry, Value::True());
        ParameterInstruction region_parameter =
            builder.make_instruction<ParameterInstruction>();
        std::array<ProgramValueRef, 1> snapshot_values = {
            ProgramValueRef(region_parameter)};
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                snapshot_values, BytecodePCOffset{7});
        std::array<InstructionId, 1> parameter_ids = {region_parameter.id()};
        std::array<InstructionId, 1> instructions = {exit.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instructions);
        std::array<ProgramValueRef, 1> arguments = {source};
        ResumeInInterpreterWithSideExitInstruction owner =
            builder.emplace_instruction<
                ResumeInInterpreterWithSideExitInstruction>(entry, arguments,
                                                            region->id());

        ControlFlowGraph *graph = builder.finalize();

        const SideExitRegion &stored =
            graph->storage()->side_exit_region(region->id());
        ASSERT_EQ(1u, stored.parameter_ids().size());
        EXPECT_EQ(region_parameter.id(), stored.parameter_ids()[0]);
        ASSERT_EQ(1u, stored.instruction_ids().size());
        EXPECT_EQ(exit.id(), stored.instruction_ids()[0]);
        EXPECT_EQ(region->id(), owner.side_exit_region());
        ASSERT_EQ(1u, owner.side_exit_arguments().size());
        EXPECT_EQ(source.instruction_id(),
                  owner.side_exit_arguments()[0].instruction_id());

        GraphQueries queries = graph->prepare_queries(GraphQuery::Uses);
        const Uses &uses = queries.uses_of(
            graph->storage()->instruction(source.instruction_id()));
        ASSERT_EQ(1u, uses.n_instruction_uses());
        EXPECT_EQ(owner.id(), uses.instruction_uses()[0].instruction);
        EXPECT_EQ(ResumeInInterpreterWithSideExitInstruction::
                      side_exit_arguments_operand_index,
                  uses.instruction_uses()[0].operand_index);
    }

    TEST(JitCfgVerifier, RejectsSideExitBindingWithWrongArity)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction region_parameter =
            builder.make_instruction<ParameterInstruction>();
        std::array<ProgramValueRef, 1> snapshot_values = {
            ProgramValueRef(region_parameter)};
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                snapshot_values, BytecodePCOffset{7});
        std::array<InstructionId, 1> parameter_ids = {region_parameter.id()};
        std::array<InstructionId, 1> instructions = {exit.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instructions);
        builder.emplace_instruction<ResumeInInterpreterWithSideExitInstruction>(
            entry, std::span<const ProgramValueRef>{}, region->id());

        expect_invalid_with(builder, "wrong number of side-exit arguments");
    }

    TEST(JitCfgVerifier, RejectsSideExitBindingWithWrongRepresentation)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef source = emplace_constant(builder, entry, Value::True());
        ParameterF64Instruction region_parameter =
            builder.make_instruction<ParameterF64Instruction>();
        std::array<ProgramValueRef, 1> snapshot_values = {
            ProgramValueRef(region_parameter)};
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                snapshot_values, BytecodePCOffset{7});
        std::array<InstructionId, 1> parameter_ids = {region_parameter.id()};
        std::array<InstructionId, 1> instructions = {exit.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instructions);
        std::array<ProgramValueRef, 1> arguments = {source};
        builder.emplace_instruction<ResumeInInterpreterWithSideExitInstruction>(
            entry, arguments, region->id());

        expect_invalid_with(builder, "incompatible representation");
    }

    TEST(JitCfgVerifier, RejectsSideExitRegionWithoutFinalExitToInterpreter)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef source = emplace_constant(builder, entry, Value::True());
        ParameterInstruction region_parameter =
            builder.make_instruction<ParameterInstruction>();
        MovInstruction move = builder.make_instruction<MovInstruction>(
            TaggedValueRef(region_parameter));
        std::array<InstructionId, 1> parameter_ids = {region_parameter.id()};
        std::array<InstructionId, 1> instructions = {move.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instructions);
        std::array<ProgramValueRef, 1> arguments = {source};
        builder.emplace_instruction<ResumeInInterpreterWithSideExitInstruction>(
            entry, arguments, region->id());

        expect_invalid_with(builder, "does not end in ExitToInterpreter");
    }

    TEST(JitCfgVerifier, RejectsSideExitRegionReferenceOutsideRegion)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::machine_ssa(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef source = emplace_constant(builder, entry, Value::True());
        std::array<ProgramValueRef, 1> snapshot_values = {source};
        ExitToInterpreterInstruction exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                snapshot_values, BytecodePCOffset{7});
        std::array<InstructionId, 0> parameter_ids = {};
        std::array<InstructionId, 1> instructions = {exit.id()};
        SideExitRegion *region =
            builder.make_side_exit_region(parameter_ids, instructions);
        builder.emplace_instruction<ResumeInInterpreterWithSideExitInstruction>(
            entry, std::span<const ProgramValueRef>{}, region->id());

        expect_invalid_with(builder, "outside the region or before");
    }

    TEST(JitCfg, ParallelEdgesCarryIndependentOrderedArguments)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *join = builder.emplace_block();
        TaggedValueRef true_value =
            emplace_constant(builder, entry, Value::True());
        TaggedValueRef false_value =
            emplace_constant(builder, entry, Value::False());
        std::array<ProgramValueRef, 1> true_arguments = {true_value};
        std::array<ProgramValueRef, 1> false_arguments = {false_value};
        BlockEdge *true_edge = builder.make_block_edge(
            entry, join, std::span<const ProgramValueRef>(true_arguments));
        BlockEdge *false_edge = builder.make_block_edge(
            entry, join, std::span<const ProgramValueRef>(false_arguments));
        builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, true_value, true_edge, false_edge);
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(join);
        builder.emplace_instruction<BareReturnInstruction>(
            join, TaggedValueRef(parameter));

        ControlFlowGraph *graph = builder.finalize();

        EXPECT_TRUE(graph->is_published());
        ASSERT_EQ(1u, true_edge->arguments().size());
        EXPECT_EQ(true_value.instruction_id(),
                  true_edge->arguments()[0].instruction_id());
        ASSERT_EQ(1u, false_edge->arguments().size());
        EXPECT_EQ(false_value.instruction_id(),
                  false_edge->arguments()[0].instruction_id());
    }

    TEST(JitCfg, EntryParametersArePlacedSeparatelyFromInstructions)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction tagged_parameter =
            builder.make_instruction<ParameterInstruction>();
        builder.append_parameter(entry, tagged_parameter);
        ParameterF64Instruction f64_parameter =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        ParameterPointerInstruction pointer_parameter =
            builder.emplace_parameter<ParameterPointerInstruction>(entry);
        BareReturnInstruction return_instruction =
            builder.make_instruction<BareReturnInstruction>(
                TaggedValueRef(tagged_parameter));

        builder.append_instruction(entry, return_instruction);
        ControlFlowGraph *graph = builder.finalize();
        EXPECT_TRUE(graph->is_published());

        ASSERT_EQ(3u, entry->parameters().size());
        EXPECT_EQ(tagged_parameter, entry->parameter_at(0));
        EXPECT_EQ(f64_parameter, entry->parameter_at(1));
        EXPECT_EQ(pointer_parameter, entry->parameter_at(2));
        ASSERT_EQ(1u, entry->instructions().size());
        EXPECT_EQ(return_instruction, entry->instruction_at(0));
    }

    TEST(JitCfg, ParametersMayBelongToAnyBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        TaggedValueRef argument =
            emplace_constant(builder, entry, Value::None());
        std::array<ProgramValueRef, 1> arguments = {argument};
        BlockEdge *edge = builder.make_block_edge(
            entry, exit, std::span<const ProgramValueRef>(arguments));
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        ParameterInstruction parameter =
            builder.emplace_parameter<ParameterInstruction>(exit);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, emplace_constant(builder, exit, Value::None()));

        ControlFlowGraph *graph = builder.finalize();

        EXPECT_TRUE(graph->is_published());
        ASSERT_EQ(1u, exit->parameters().size());
        EXPECT_EQ(parameter, exit->parameter_at(0));
    }

    TEST(JitCfgVerifier, RejectsWrongBlockArgumentArity)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        BlockEdge *edge = builder.make_block_edge(entry, exit);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_parameter<ParameterInstruction>(exit);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, emplace_constant(builder, exit, Value::None()));

        expect_invalid_with(builder, "supplies 0 arguments for 1 target");
    }

    TEST(JitCfgVerifier, RejectsIncompatibleBlockArgumentRepresentation)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        ParameterF64Instruction argument =
            builder.emplace_parameter<ParameterF64Instruction>(entry);
        std::array<ProgramValueRef, 1> arguments = {ProgramValueRef(argument)};
        BlockEdge *edge = builder.make_block_edge(
            entry, exit, std::span<const ProgramValueRef>(arguments));
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_parameter<ParameterInstruction>(exit);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, emplace_constant(builder, exit, Value::None()));

        expect_invalid_with(builder, "incompatible value representation");
    }

    TEST(JitCfgVerifier, RejectsUnavailableBlockArgument)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        ParameterInstruction unavailable =
            builder.emplace_parameter<ParameterInstruction>(exit);
        std::array<ProgramValueRef, 1> arguments = {
            ProgramValueRef(unavailable)};
        BlockEdge *edge = builder.make_block_edge(
            entry, exit, std::span<const ProgramValueRef>(arguments));
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_instruction<BareReturnInstruction>(
            exit, TaggedValueRef(unavailable));

        expect_invalid_with(builder, "outside its source block or after");
    }

    TEST(JitCfgVerifier, RejectsEmptyBlock)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        builder.emplace_block();

        expect_invalid_with(builder, "has no instructions");
    }

    TEST(JitCfgVerifier, RejectsNonTerminatorAsFinalInstruction)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        builder.append_instruction(
            entry, builder.make_instruction<ConstInstruction>(Value::None()));

        expect_invalid_with(builder, "does not end in a block terminator");
    }

    TEST(JitCfgVerifier, RejectsTerminatorBeforeFinalInstruction)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        TaggedValueRef none = emplace_constant(builder, entry, Value::None());
        builder.append_instruction(
            entry, builder.make_instruction<BareReturnInstruction>(none));
        builder.append_instruction(
            entry, builder.make_instruction<BareReturnInstruction>(none));

        expect_invalid_with(builder,
                            "block terminator before its final instruction");
    }

    TEST(JitCfgVerifier, RejectsConditionalBranchThatReusesOneEdge)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        Block *exit = builder.emplace_block();
        BlockEdge *edge = builder.make_block_edge(entry, exit);
        builder.append_instruction(
            entry,
            builder.make_instruction<ConditionalBranchInstruction>(
                emplace_constant(builder, entry, Value::True()), edge, edge));
        builder.append_instruction(
            exit, builder.make_instruction<BareReturnInstruction>(
                      emplace_constant(builder, exit, Value::None())));

        expect_invalid_with(builder, "reuses one block edge");
    }

    TEST(JitCfgVerifier, RejectsEdgeReferencedByTheWrongSource)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *declared_source = builder.emplace_block();
        Block *actual_source = builder.emplace_block();
        Block *target = builder.emplace_block();
        BlockEdge *edge = builder.make_block_edge(declared_source, target);
        builder.append_instruction(
            declared_source,
            builder.make_instruction<BareReturnInstruction>(
                emplace_constant(builder, declared_source, Value::None())));
        builder.append_instruction(
            actual_source,
            builder.make_instruction<UnconditionalBranchInstruction>(edge));
        builder.append_instruction(
            target, builder.make_instruction<BareReturnInstruction>(
                        emplace_constant(builder, target, Value::None())));

        expect_invalid_with(builder, "as its source but is referenced by");
    }

    TEST(JitCfgVerifier, RejectsReferenceToAnUnplacedInstruction)
    {
        CompilationSession session{test::compiler_thread()};
        auto builder = GraphBuilder::core(session);
        Block *entry = builder.emplace_block();
        ParameterInstruction unplaced =
            builder.make_instruction<ParameterInstruction>();
        builder.append_instruction(
            entry, builder.make_instruction<BareReturnInstruction>(
                       TaggedValueRef(unplaced)));

        expect_invalid_with(builder,
                            "outside its block or before its definition");
    }

    TEST(JitCfgVerifier, RejectsReferenceAcrossBlocks)
    {
        for(auto level: {IRLevel::Core, IRLevel::Machine})
        {
            CompilationSession session{test::compiler_thread()};
            auto builder = level == IRLevel::Core
                               ? GraphBuilder::core(session)
                               : GraphBuilder::machine(session, {});
            Block *entry = builder.emplace_block();
            Block *exit = builder.emplace_block();
            ParameterInstruction parameter =
                builder.make_instruction<ParameterInstruction>();
            builder.append_parameter(entry, parameter);
            BlockEdge *edge = builder.make_block_edge(entry, exit);
            builder.append_instruction(
                entry,
                builder.make_instruction<UnconditionalBranchInstruction>(edge));
            builder.append_instruction(
                exit, builder.make_instruction<BareReturnInstruction>(
                          TaggedValueRef(parameter)));

            expect_invalid_with(builder,
                                "outside its block or before its definition");
        }
    }

    TEST(JitCfg, OneStorageCanOwnMultipleGraphs)
    {
        CompilationSession session{test::compiler_thread()};
        auto first_builder = GraphBuilder::core(session);
        Block *first_entry = first_builder.emplace_block();
        first_builder.append_instruction(
            first_entry,
            first_builder.make_instruction<BareReturnInstruction>(
                emplace_constant(first_builder, first_entry, Value::None())));
        ControlFlowGraph *first_graph = first_builder.finalize();

        auto second_builder = GraphBuilder::core(session);
        Block *second_entry = second_builder.emplace_block();
        second_builder.append_instruction(
            second_entry,
            second_builder.make_instruction<BareReturnInstruction>(
                emplace_constant(second_builder, second_entry, Value::None())));
        ControlFlowGraph *second_graph = second_builder.finalize();

        EXPECT_NE(first_graph, second_graph);
        EXPECT_EQ(ControlFlowGraphId(0), first_graph->id());
        EXPECT_EQ(ControlFlowGraphId(1), second_graph->id());
        EXPECT_NE(first_entry->id(), second_entry->id());
        EXPECT_TRUE(first_graph->is_published());
        EXPECT_TRUE(second_graph->is_published());
    }

}  // namespace cl::jit
