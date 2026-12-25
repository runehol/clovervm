#include "jit/allocation/live_range_scanner.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/allocation/packing.h"
#include "jit/bytecode_state.h"
#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit_allocation_target.h"
#include "runtime/trusted_handler.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace cl::jit::allocation
{
    TEST(JitAllocationScanner, RecordsForwardAndBackedgeEndpointsInScanOrder)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *loop = builder.emplace_block();
        builder.set_loop_depth(loop, 1);
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto x = builder.emplace_parameter<ParameterInstruction>(loop);
        const auto y = builder.emplace_parameter<ParameterInstruction>(loop);
        const std::array initial{ProgramValueRef(a), ProgramValueRef(a)};
        const std::array again{ProgramValueRef(y), ProgramValueRef(x)};
        BlockEdge *forward = builder.make_block_edge(entry, loop, initial);
        BlockEdge *back = builder.make_block_edge(loop, loop, again);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    forward);
        builder.emplace_instruction<UnconditionalBranchInstruction>(loop, back);
        const ControlFlowGraph &graph = *builder.finalize();
        const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                a, {},
                ResultConstraint{AccessTiming::Late,
                                 cl::jit::LocationRequirement::fixed(fixed)})});

        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(test::target, scan));
        EXPECT_EQ((std::vector<Frequency>{{0, 1}, {6, 10}}),
                  scanned.value().frequencies);
        ASSERT_EQ(3u, scan.live_ranges.size());
        const LiveRangeOccurrence input{LiveRangeId(0), 0};
        const LiveRangeOccurrence first{LiveRangeId(1), 0};
        const LiveRangeOccurrence second{LiveRangeId(2), 0};
        EXPECT_EQ(OccurrenceAnchor::result(x.id()),
                  scan.occurrence(first).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(y.id()),
                  scan.occurrence(second).anchor);
        EXPECT_EQ(1u, scan.occurrence(input).position);
        EXPECT_EQ(7u, scan.occurrence(first).position);
        EXPECT_EQ(7u, scan.occurrence(second).position);
        EXPECT_EQ(OccurrenceAnchor::result(a.id()),
                  scan.occurrence(input).anchor);
        EXPECT_EQ(fixed, scan.occurrence(input).requirement.fixed_location());
        EXPECT_TRUE(scan.occurrence(first).requirement.kind() ==
                    LocationRequirement::Kind::AnyLocation);

        ASSERT_EQ(4u, scan.connections.size());
        const auto check = [&](size_t i, LiveRangeId range,
                               OccurrenceIndex index, const BlockEdge *edge,
                               size_t argument, Position exit) {
            const Connection &connection = scan.connections[i];
            ASSERT_EQ((LiveRangeOccurrence{range, index}), connection.source);
            EXPECT_EQ(edge == back ? 10u : 1u, connection.frequency);
            EXPECT_FALSE(scan.occurrence(connection.source)
                             .requirement.benefits_from_register());
            EXPECT_EQ(OccurrenceAnchor::result(
                          edge->target()->parameter_ids()[argument]),
                      scan.occurrence(connection.destination).anchor);
            const Occurrence &use = scan.occurrence(connection.source);
            EXPECT_EQ(OccurrenceAnchor::edge_argument(edge->id(), argument),
                      use.anchor);
            EXPECT_EQ(exit, use.position);
            EXPECT_EQ(OccurrenceKind::Use, use.kind);
            EXPECT_TRUE(use.requirement.kind() ==
                        LocationRequirement::Kind::AnyLocation);
        };
        check(0, input.range, 1, forward, 0, 4);
        check(1, input.range, 2, forward, 1, 4);
        check(2, second.range, 1, back, 0, 10);
        check(3, first.range, 1, back, 1, 10);
    }

    TEST(JitAllocationScanner, EdgeMatchingPreservesSameAsInputConnections)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *next_block = builder.emplace_block();
        builder.set_loop_depth(entry, 2);
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto b =
            builder.emplace_parameter<ParameterInstruction>(next_block);
        const auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(a));
        const std::array args{ProgramValueRef(op)};
        BlockEdge *edge = builder.make_block_edge(entry, next_block, args);
        builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                    edge);
        builder.emplace_instruction<BareReturnInstruction>(next_block,
                                                           TaggedValueRef(b));
        const auto &graph = *builder.finalize();
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                op, {},
                ResultConstraint{
                    AccessTiming::Late,
                    cl::jit::LocationRequirement::same_as_input(0)})});
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(test::target, scan));
        ASSERT_EQ(2u, scan.connections.size());
        const Connection &reuse = scan.connections[0];
        const Connection &branch = scan.connections[1];
        EXPECT_EQ(100u, reuse.frequency);
        EXPECT_EQ(1u, branch.frequency);
        const PackedProblem packed = finalize(test::target, scan, pack(scan),
                                              scanned.value().frequencies);
        // Entry parameter and both arithmetic uses benefit at depth two.
        EXPECT_EQ((std::vector<RegisterBenefit>{0, 100, 200, 300}),
                  packed.bundles.front().prefix_benefit);
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0),
                  scan.occurrence(reuse.source).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(op.id()),
                  scan.occurrence(reuse.destination).anchor);
        EXPECT_EQ(reuse.destination.range, branch.source.range);
        EXPECT_EQ(OccurrenceAnchor::edge_argument(edge->id(), 0),
                  scan.occurrence(branch.source).anchor);
        EXPECT_EQ(OccurrenceAnchor::result(b.id()),
                  scan.occurrence(branch.destination).anchor);
    }

    TEST(JitAllocationScanner, ParameterRangesRetainTheirAllocationType)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_parameter<ParameterF64Instruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(a));
        const ControlFlowGraph &graph = *builder.finalize();
        const AllocationConstraints constraints(test::target, {});
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &ranges = scanned.value().scan.live_ranges;
        ASSERT_EQ(3u, ranges.size());
        EXPECT_EQ(AllocationType::GPR64Tagged, ranges[0].type);
        EXPECT_EQ(AllocationType::GPR64Raw, ranges[1].type);
        EXPECT_EQ(AllocationType::SIMD64, ranges[2].type);
        ASSERT_EQ(2u, ranges[0].occurrences.size());
        ASSERT_EQ(1u, ranges[1].occurrences.size());
        ASSERT_EQ(1u, ranges[2].occurrences.size());
        for(const LiveRange &range: ranges)
        {
            EXPECT_EQ(OccurrenceKind::Def, range.occurrences.front().kind);
            EXPECT_TRUE(range.occurrences.front().requirement.kind() ==
                        LocationRequirement::Kind::AnyRegister);
        }
    }

    TEST(JitAllocationScanner, AppendsRepeatedOperandsInPhaseOrder)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto op = builder.emplace_instruction<AndSMIInstruction>(
            entry, TaggedValueRef(a), TaggedValueRef(a));
        builder.emplace_instruction<BareReturnInstruction>(entry,
                                                           TaggedValueRef(op));
        const ControlFlowGraph &graph = *builder.finalize();
        const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                op,
                {{0, AccessTiming::Late,
                  cl::jit::LocationRequirement::any_location()}},
                ResultConstraint{AccessTiming::Early,
                                 cl::jit::LocationRequirement::fixed(fixed)})});
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(test::target, scan));
        ASSERT_EQ(2u, scan.live_ranges.size());
        const auto &input = scan.live_ranges[0].occurrences;
        ASSERT_EQ(3u, input.size());
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 1), input[1].anchor);
        EXPECT_EQ(2u, input[1].position);
        EXPECT_TRUE(input[1].requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0), input[2].anchor);
        EXPECT_EQ(3u, input[2].position);
        EXPECT_TRUE(input[2].requirement.kind() ==
                    LocationRequirement::Kind::AnyLocation);
        const auto &output = scan.live_ranges[1].occurrences;
        ASSERT_EQ(2u, output.size());
        EXPECT_EQ(OccurrenceAnchor::result(op.id()), output[0].anchor);
        EXPECT_EQ(2u, output[0].position);
        EXPECT_EQ(fixed, output[0].requirement.fixed_location());
    }

    TEST(JitAllocationScanner, GuardAliasesInputAndKeepsLateRecoveryReads)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto captured = builder.make_instruction<ParameterInstruction>();
        std::array values{ProgramValueRef(captured)};
        const auto exit =
            builder.make_instruction<ExitToInterpreterInstruction>(
                values, BytecodePCOffset{9});
        std::array params{captured.id()};
        std::array body{exit.id()};
        const auto region = builder.make_side_exit_region(params, body)->id();
        std::array args{ProgramValueRef(a)};
        const auto guard =
            builder.emplace_instruction<InlineTagGuardWithSideExitInstruction>(
                entry, TaggedValueRef(a), args, TaggedValueClass::smi(),
                region);
        const auto add =
            builder.emplace_instruction<AddSMIWithSideExitInstruction>(
                entry, TaggedValueRef(guard), TaggedValueRef(a), args, region);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(add));
        const ControlFlowGraph &graph = *builder.finalize();
        const auto constraints = make_aarch64_allocation_constraints(graph);
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const auto &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(constraints.target(), scan));
        ASSERT_EQ(2u, scan.live_ranges.size());
        const auto &input = scan.live_ranges[0].occurrences;
        ASSERT_EQ(6u, input.size());
        const auto check = [&](size_t i, Instruction instruction,
                               size_t operand, Position position) {
            EXPECT_EQ(OccurrenceKind::Use, input[i].kind);
            EXPECT_EQ(OccurrenceAnchor::operand(instruction.id(), operand),
                      input[i].anchor);
            EXPECT_EQ(position, input[i].position);
            EXPECT_EQ(position == early(position),
                      input[i].requirement.benefits_from_register());
            if(position == late(position))
                EXPECT_TRUE(input[i].requirement.kind() ==
                            LocationRequirement::Kind::AnyLocation);
            else
                EXPECT_TRUE(input[i].requirement.kind() ==
                            LocationRequirement::Kind::AnyRegister);
        };
        check(1, guard, 0, 2);
        check(2, guard, guard.side_exit_arguments_operand_index, 3);
        check(3, add, 0, 4);
        check(4, add, 1, 4);
        check(5, add, add.side_exit_arguments_operand_index, 5);
        const auto &output = scan.live_ranges[1].occurrences;
        ASSERT_EQ(2u, output.size());
        EXPECT_EQ(OccurrenceAnchor::result(add.id()), output[0].anchor);
        EXPECT_EQ(5u, output[0].position);
        EXPECT_TRUE(output[0].requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(OccurrenceAnchor::operand(ret.id(), 0), output[1].anchor);
        EXPECT_EQ(6u, output[1].position);
        EXPECT_TRUE(output[1].requirement.kind() ==
                    LocationRequirement::Kind::FixedLocation);
    }

    TEST(JitAllocationScanner, UsesAArch64EntryLocations)
    {
        cl::test::VmTestContext context;
        CodeObject *code = context.compile_file(L"pass\n");
        code->function_signature.n_parameters = 1;
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        Block *entry = builder.emplace_block();
        const auto argument =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const std::array<Instruction, FrameHeaderSize> header{
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
            builder.emplace_parameter<ParameterPointerInstruction>(entry),
            builder.emplace_parameter<ParameterInstruction>(entry),
            builder.emplace_parameter<ParameterPointerInstruction>(entry)};
        const auto accumulator =
            builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<ReturnInstruction>(
            entry, TaggedValueRef(argument), PointerRef(header[0]),
            TaggedValueRef(header[2]), PointerRef(header[3]));
        const auto &graph = *builder.finalize();
        const auto constraints = make_aarch64_allocation_constraints(graph);
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(constraints.target(), scan));
        EXPECT_TRUE(feasible(constraints.target(), scan));
        const auto check = [&](Instruction parameter,
                               PhysicalLocation expected) {
            const auto it = std::ranges::find(
                scan.live_ranges, OccurrenceAnchor::result(parameter.id()),
                [](const LiveRange &range) {
                    return range.occurrences.front().anchor;
                });
            ASSERT_NE(scan.live_ranges.end(), it);
            const Occurrence &def = it->occurrences.front();
            EXPECT_EQ(1u, def.position);
            EXPECT_EQ(expected, def.requirement.fixed_location());
            EXPECT_EQ(expected.is_register(),
                      def.requirement.benefits_from_register());
            if(parameter.id() == header[0].id())
            {
                const auto &read = it->occurrences.back().requirement;
                ASSERT_EQ(LocationRequirement::Kind::AnyLocation, read.kind());
                EXPECT_EQ(RegisterPreference::PreferRegister,
                          read.register_preference());
                EXPECT_TRUE(read.benefits_from_register());
            }
        };
        check(argument, PhysicalLocation::reg({RegisterClass::GPR, 0}));
        check(accumulator, PhysicalLocation::reg({RegisterClass::GPR, 20}));
        for(size_t i = 0; i < header.size(); ++i)
            check(header[i], PhysicalLocation::stack(StackLocation(
                                 StackLocationKind::LocalOrTemporary,
                                 static_cast<int32_t>(i * sizeof(Value)))));
    }

    TEST(JitAllocationScanner, RepeatedCallArgumentsPrecedeClobbers)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        std::array args{TaggedValueRef(a), TaggedValueRef(a)};
        const auto handler =
            +[](ThreadState *, Value left, Value) { return left; };
        const auto call =
            builder.emplace_instruction<TrustedHandlerCallInstruction>(
                entry, args, erase_trusted_handler_target(handler));
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(call));
        const auto &graph = *builder.finalize();
        const auto constraints = make_aarch64_allocation_constraints(graph);
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(constraints.target(), scan));
        EXPECT_TRUE(feasible(constraints.target(), scan));
        const auto &input = scan.live_ranges.front().occurrences;
        ASSERT_EQ(3u, input.size());
        for(uint8_t i = 1; i <= 2; ++i)
        {
            EXPECT_EQ(OccurrenceAnchor::operand(
                          call.id(), call.arguments_operand_index + i - 1),
                      input[i].anchor);
            EXPECT_EQ(2u, input[i].position);
            EXPECT_EQ(PhysicalRegister(RegisterClass::GPR, i),
                      input[i].requirement.fixed_location().reg());
        }
        RegisterSet expected;
        for(const auto &constraint: constraints.instruction_overrides())
            if(constraint.instruction_id() == call.id())
                expected = constraint.clobbers();
        RegisterSet seen;
        for(const LiveRange &range: scan.live_ranges)
        {
            const Occurrence &def = range.occurrences.front();
            if(def.anchor.kind() != OccurrenceAnchor::Kind::Clobber)
                continue;
            EXPECT_EQ(OccurrenceAnchor::clobber(call.id(), seen.size()),
                      def.anchor);
            EXPECT_EQ(1u, range.occurrences.size());
            EXPECT_EQ((Interval{3, 4}), range.interval());
            const PhysicalRegister reg = def.requirement.fixed_location().reg();
            EXPECT_EQ(allocation_type_64(reg.register_class()), range.type);
            EXPECT_TRUE(def.requirement.benefits_from_register());
            seen.insert(reg);
        }
        EXPECT_EQ(expected, seen);
        EXPECT_TRUE(seen.contains({RegisterClass::GPR, 1}));
        EXPECT_TRUE(seen.contains({RegisterClass::GPR, 2}));
        EXPECT_TRUE(seen.contains({RegisterClass::SIMD, 0}));
        EXPECT_FALSE(seen.contains({RegisterClass::GPR, 0}));
    }

    TEST(JitAllocationScanner, TemporariesCoverBothPhasesWithoutAResult)
    {
        CompilationSession session{cl::test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const auto a = builder.emplace_parameter<ParameterInstruction>(entry);
        const auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(a));
        const auto &graph = *builder.finalize();
        using Requirement = cl::jit::LocationRequirement;
        const PhysicalLocation fixed = PhysicalLocation::reg(test::simds[0]);
        const AllocationConstraints constraints(
            test::target,
            {InstructionAllocationConstraints(
                ret, {}, std::nullopt,
                {TemporaryConstraint(
                     Requirement::any_register(RegisterClass::GPR)),
                 TemporaryConstraint(Requirement::fixed(fixed))})});
        const auto scanned = allocation::scan_live_ranges(graph, constraints);
        ASSERT_TRUE(scanned);
        const LiveRangeScan &scan = scanned.value().scan;
        ASSERT_TRUE(well_formed(test::target, scan));
        EXPECT_TRUE(feasible(test::target, scan));
        const auto &ranges = scan.live_ranges;
        ASSERT_EQ(3u, ranges.size());
        for(size_t i = 0; i < 2; ++i)
        {
            const LiveRange &range = ranges[i + 1];
            ASSERT_EQ(1u, range.occurrences.size());
            EXPECT_EQ(OccurrenceAnchor::temporary(ret.id(), i),
                      range.occurrences.front().anchor);
            EXPECT_TRUE(
                range.occurrences.front().requirement.benefits_from_register());
            EXPECT_EQ((Interval{2, 4}), range.interval());
        }
        EXPECT_EQ(AllocationType::GPR64Raw, ranges[1].type);
        EXPECT_TRUE(ranges[1].occurrences.front().requirement.kind() ==
                    LocationRequirement::Kind::AnyRegister);
        EXPECT_EQ(AllocationType::SIMD64, ranges[2].type);
        EXPECT_EQ(fixed,
                  ranges[2].occurrences.front().requirement.fixed_location());
    }

    namespace
    {
        enum class ReusedInput
        {
            Dying,
            LiveThrough,
            Repeated
        };

        void check_reused_input(ReusedInput scenario)
        {
            CompilationSession session{cl::test::compiler_thread()};
            GraphBuilder builder(session, IRLevel::MachineSSA);
            Block *entry = builder.emplace_block();
            const auto a =
                builder.emplace_parameter<ParameterInstruction>(entry);
            const auto c =
                scenario == ReusedInput::Repeated
                    ? a
                    : builder.emplace_parameter<ParameterInstruction>(entry);
            const auto op = builder.emplace_instruction<AndSMIInstruction>(
                entry, TaggedValueRef(c), TaggedValueRef(a));
            builder.emplace_instruction<BareReturnInstruction>(
                entry, scenario == ReusedInput::LiveThrough
                           ? TaggedValueRef(a)
                           : TaggedValueRef(op));
            const auto &graph = *builder.finalize();

            // Reuse operand one even when both operands name the same value.
            using Requirement = cl::jit::LocationRequirement;
            const PhysicalLocation fixed = PhysicalLocation::reg(test::gprs[0]);
            const AllocationConstraints constraints(
                test::target,
                {InstructionAllocationConstraints(
                    op, {{0, AccessTiming::Early, Requirement::fixed(fixed)}},
                    ResultConstraint{AccessTiming::Late,
                                     Requirement::same_as_input(1)})});
            const auto scanned =
                allocation::scan_live_ranges(graph, constraints);
            ASSERT_TRUE(scanned);
            const LiveRangeScan &scan = scanned.value().scan;
            ASSERT_TRUE(well_formed(test::target, scan));
            EXPECT_TRUE(feasible(test::target, scan));
            ASSERT_EQ(1u, scan.connections.size());
            const Connection &reuse = scan.connections.front();
            const Occurrence &source = scan.occurrence(reuse.source);
            const Occurrence &result = scan.occurrence(reuse.destination);
            EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 1), source.anchor);
            EXPECT_EQ(2u, source.position);
            EXPECT_EQ(OccurrenceAnchor::result(op.id()), result.anchor);
            EXPECT_EQ(3u, result.position);
            EXPECT_TRUE(result.requirement.kind() ==
                        LocationRequirement::Kind::AnyRegister);
            const auto it = std::ranges::find(
                scan.live_ranges, OccurrenceAnchor::result(c.id()),
                [](const LiveRange &range) {
                    return range.occurrences.front().anchor;
                });
            ASSERT_NE(scan.live_ranges.end(), it);
            const auto &other = it->occurrences.back();
            EXPECT_EQ(OccurrenceAnchor::operand(op.id(), 0), other.anchor);
            EXPECT_EQ(3u, other.position);
            EXPECT_EQ(fixed, other.requirement.fixed_location());

            const PackingState state = pack(scan);
            EXPECT_EQ(scenario == ReusedInput::Dying,
                      state.range(reuse.source.range).owner ==
                          state.range(reuse.destination.range).owner);
            const PackedProblem packed = finalize(test::target, scan, state,
                                                  scanned.value().frequencies);
            for(const Bundle &bundle: packed.bundles)
                for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
                    if(bundle.occurrences[i].anchor == source.anchor)
                    {
                        const auto connections = bundle.incident(i, i + 1);
                        ASSERT_EQ(1u, connections.size());
                        EXPECT_EQ(result.anchor,
                                  packed.occurrence(connections.front().other)
                                      .anchor);
                        return;
                    }
            FAIL() << "Missing reused operand after packing";
        }
    }  // namespace

    TEST(JitAllocationScanner, MergesDyingReusedInput)
    {
        check_reused_input(ReusedInput::Dying);
    }

    TEST(JitAllocationScanner, KeepsLiveThroughReusedInputSeparate)
    {
        check_reused_input(ReusedInput::LiveThrough);
    }

    TEST(JitAllocationScanner, ConnectsOnlyTheReusedOccurrenceOfARepeatedInput)
    {
        check_reused_input(ReusedInput::Repeated);
    }
}  // namespace cl::jit::allocation
