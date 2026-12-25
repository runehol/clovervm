#include "jit/allocation/live_range_scanner.h"

#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "jit_allocation_target.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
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

        LiveRangeScanner scanner(graph, constraints);
        for_each_numbered_block(graph,
                                [&](const Block &block, BlockPositions p) {
                                    scanner.begin_block(block, p);
                                    scanner.scan_edge_arguments(block, p.exit);
                                });
        scanner.require_all_overrides_consumed();
        const LiveRangeScan &scan = scanner.result.scan;
        ASSERT_TRUE(well_formed(test::target, scan));
        EXPECT_EQ((std::vector<Frequency>{{0, 1}, {6, 10}}),
                  scanner.result.frequencies);
        ASSERT_EQ(3u, scan.live_ranges.size());
        ASSERT_EQ(3u, scanner.parameters.size());
        const auto input = scanner.parameters.at(a.id());
        const auto first = scanner.parameters.at(x.id());
        const auto second = scanner.parameters.at(y.id());
        EXPECT_EQ(0u, input.index);
        EXPECT_EQ(0u, first.index);
        EXPECT_EQ(0u, second.index);
        EXPECT_EQ(1u, scan.occurrence(input).position);
        EXPECT_EQ(7u, scan.occurrence(first).position);
        EXPECT_EQ(7u, scan.occurrence(second).position);
        EXPECT_EQ(OccurrenceAnchor::result(a.id()),
                  scan.occurrence(input).anchor);
        EXPECT_EQ(fixed,
                  std::get<FixedLocation>(scan.occurrence(input).requirement)
                      .location);
        EXPECT_TRUE(std::holds_alternative<AnyLocation>(
            scan.occurrence(first).requirement));

        ASSERT_EQ(4u, scanner.arguments.size());
        const auto check = [&](size_t i, LiveRangeId range,
                               OccurrenceIndex index, const BlockEdge *edge,
                               size_t argument, Position exit) {
            const auto &endpoint = scanner.arguments[i];
            ASSERT_EQ((LiveRangeOccurrence{range, index}), endpoint.source);
            EXPECT_EQ(edge->target()->parameter_ids()[argument],
                      endpoint.parameter);
            const Occurrence &use = scan.occurrence(endpoint.source);
            EXPECT_EQ(OccurrenceAnchor::edge_argument(edge->id(), argument),
                      use.anchor);
            EXPECT_EQ(exit, use.position);
            EXPECT_EQ(OccurrenceKind::Use, use.kind);
            EXPECT_TRUE(std::holds_alternative<AnyLocation>(use.requirement));
        };
        check(0, input.range, 1, forward, 0, 4);
        check(1, input.range, 2, forward, 1, 4);
        check(2, second.range, 1, back, 0, 10);
        check(3, first.range, 1, back, 1, 10);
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
        LiveRangeScanner scanner(graph, constraints);
        for_each_numbered_block(graph,
                                [&](const Block &block, BlockPositions p) {
                                    scanner.begin_block(block, p);
                                });
        const auto &ranges = scanner.result.scan.live_ranges;
        ASSERT_EQ(3u, ranges.size());
        EXPECT_EQ(AllocationType::GPR64Tagged, ranges[0].type);
        EXPECT_EQ(AllocationType::GPR64Raw, ranges[1].type);
        EXPECT_EQ(AllocationType::SIMD64, ranges[2].type);
        for(const LiveRange &range: ranges)
        {
            ASSERT_EQ(1u, range.occurrences.size());
            EXPECT_EQ(OccurrenceKind::Def, range.occurrences.front().kind);
            EXPECT_TRUE(std::holds_alternative<AnyRegister>(
                range.occurrences.front().requirement));
        }
    }
}  // namespace cl::jit::allocation
