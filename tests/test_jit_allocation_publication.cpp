#include "jit/regalloc/publication.h"

#include "allocation_differential/placement.h"
#include "jit/regalloc/assignment.h"
#include "jit/regalloc/split.h"
#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        constexpr Frequency uniform[] = {{0, 1}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const auto x2 = PhysicalLocation::reg({RegisterClass::GPR, 2});
        const auto fixed = LocationRequirement::fixed;

        PackedProblem prepare(const LiveRangeScan &scan)
        {
            EXPECT_TRUE(well_formed(test::target, scan));
            return finalize(test::target, scan, pack(scan), uniform);
        }

        // Start at each site and reconstruct each definition from its
        // occurrences and split points, independently of SliceCoverage.
        std::vector<UnresolvedReferenceMap>
        check_maps(const PackedProblem &problem,
                   const RegisterAllocationResult &assigned,
                   std::span<const ReferenceMapSite> sites, size_t count)
        {
            OccurrenceAssignments locations;
            std::vector<UnresolvedReferenceMap> maps(count);
            publish_slices(problem, assigned, locations, sites, maps);
            std::vector<UnresolvedReferenceMap> expected(count);
            for(const ReferenceMapSite &site: sites)
                for(size_t i = 0; i < problem.bundles.size(); ++i)
                {
                    const BundleId bundle_id(static_cast<uint32_t>(i));
                    const Bundle &bundle = problem.bundle(bundle_id);
                    for(SliceId id: assigned.partition(bundle_id).slices)
                    {
                        const PhysicalLocation location = assigned.location(id);
                        if(bundle.type != GPR64Tagged ||
                           (location.is_stack() &&
                            location.stack().kind() ==
                                StackLocationKind::FrameHeader))
                            continue;
                        for(Interval run: test::reference_coverage(
                                bundle, assigned.bounds(id)))
                            if(run.start <= site.position &&
                               next(site.position) <= run.stop)
                                expected.at(site.id.value())
                                    .locations.push_back(location);
                    }
                }
            EXPECT_EQ(count, maps.size());
            for(size_t i = 0; i < count; ++i)
                EXPECT_TRUE(std::ranges::is_permutation(expected[i].locations,
                                                        maps.at(i).locations))
                    << "map " << i;
            return maps;
        }
    }  // namespace

    TEST(JitAllocationPublication, ReferenceMapsRespectDefinitionBoundaries)
    {
        // One tagged bundle covers [1,5), [5,9) and [13,17).
        // A raw value reuses x0 in the gap.
        const InstructionId reuse(1);
        const auto problem = prepare(
            {{{GPR64Tagged,
               {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                {4, Use, A::operand(reuse, 0), fixed(x0)}}},
              {GPR64Tagged,
               {{5, Def, A::result(reuse), fixed(x0)},
                {8, Use, A::edge_argument(BlockEdgeId(0), 0), fixed(x0)}}},
              {GPR64Tagged,
               {{13, Def, A::result(InstructionId(2)), fixed(x0)},
                {16, Use, A::operand(InstructionId(3), 0), fixed(x0)}}},
              {GPR64Raw,
               {{9, Def, A::result(InstructionId(4)), fixed(x0)},
                {12, Use, A::operand(InstructionId(5), 0), fixed(x0)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
              {{LiveRangeId(1), 1}, {LiveRangeId(2), 0}}}});
        ASSERT_EQ(2u, problem.bundles.size());
        const auto result = assign(test::target, problem, uniform);
        ASSERT_TRUE(result);
        const ReferenceMapSite sites[] = {{2, ReferenceMapId(4)},
                                          {4, ReferenceMapId(0)},
                                          {6, ReferenceMapId(3)},
                                          {10, ReferenceMapId(2)},
                                          {14, ReferenceMapId(5)}};
        const auto maps = check_maps(problem, *result, sites, 6);
        EXPECT_TRUE(maps[0].locations.empty());
        EXPECT_TRUE(maps[1].locations.empty());
        EXPECT_TRUE(maps[2].locations.empty());
        for(size_t i = 3; i < 6; ++i)
            EXPECT_EQ(std::vector{x0}, maps[i].locations);
        check_maps(problem, *result, {}, 3);
    }

    TEST(JitAllocationPublication, ReferenceMapsIncludeTransferOnlySpills)
    {
        const auto problem =
            prepare({{{GPR64Tagged,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {8, Use, A::operand(InstructionId(1), 0), fixed(x1)}}}},
                     {}});
        auto state = initial_allocation_state(test::target, problem, 0);
        const BundleId bundle(0);
        const auto first = split(test::target, problem, state,
                                 state.owning_slice({bundle, 0}), {1, 4});
        split(test::target, problem, state, first.right, {1, 6});
        ASSERT_TRUE(differential::try_place(test::target, problem, state,
                                            bundle, 1,
                                            differential::SpillRequest{8, 0}));
        const PhysicalLocation spill = state.spill_region.slot(GPR64Tagged, 0);
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);
        const ReferenceMapSite sites[] = {{2, ReferenceMapId(0)},
                                          {4, ReferenceMapId(1)},
                                          {6, ReferenceMapId(2)}};
        const auto maps = check_maps(problem, *result, sites, 3);
        EXPECT_EQ(std::vector{x0}, maps[0].locations);
        EXPECT_EQ(std::vector{spill}, maps[1].locations);
        EXPECT_EQ(std::vector{x1}, maps[2].locations);
    }

    TEST(JitAllocationPublication, ReferenceMapsKeepLiveCopiesAndSkipHeader)
    {
        using enum StackLocationKind;
        const auto header = PhysicalLocation::stack({FrameHeader, 16});
        const auto incoming = PhysicalLocation::stack({IncomingParameter, 32});
        const auto outgoing =
            PhysicalLocation::stack({OutgoingCallArgument, 32});
        const InstructionId use(2), call(3);
        const auto problem = prepare(
            {{{GPR64Tagged,
               {{1, Def, A::result(InstructionId(0)), fixed(header)},
                {5, Use, A::operand(use, 0), fixed(header)},
                {6, Use, A::operand(call, 0), fixed(x1)}}},
              {GPR64Tagged,
               {{1, Def, A::result(InstructionId(1)), fixed(incoming)},
                {8, Use, A::operand(InstructionId(4), 0), fixed(incoming)}}},
              {GPR64Tagged,
               {{1, Def, A::result(InstructionId(5)), fixed(x0)},
                {5, Use, A::operand(use, 1), fixed(x0)},
                {6, Use, A::operand(call, 1), fixed(outgoing)}}},
              {GPR64Tagged, {{7, Def, A::clobber(call, 0), fixed(outgoing)}}}},
             {}});
        auto state = initial_allocation_state(test::target, problem, 0);
        // Both sources are still read Late after the copies made at 4.
        for(BundleId id: {BundleId(0), BundleId(2)})
            split(test::target, problem, state, state.owning_slice({id, 0}),
                  {2, 4});
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);
        const ReferenceMapSite sites[] = {{4, ReferenceMapId(0)},
                                          {6, ReferenceMapId(1)}};
        const auto maps = check_maps(problem, *result, sites, 2);
        EXPECT_TRUE(std::ranges::is_permutation(
            std::vector{x0, x1, incoming, outgoing}, maps[0].locations));
        EXPECT_EQ(std::vector{incoming}, maps[1].locations);
    }

    TEST(JitAllocationPublication, RepeatedReceiversReadOneIncomingRegister)
    {
        const InstructionId call(1);
        const auto problem =
            prepare({{{GPR64Tagged,
                       {{1, Def, A::result(InstructionId(0)), fixed(x1)},
                        {2, Use, A::operand(call, 0), fixed(x0)},
                        {2, Use, A::operand(call, 1), fixed(x1)},
                        {2, Use, A::operand(call, 2), fixed(x2)}}}},
                     {}});
        auto state = initial_allocation_state(test::target, problem, 0);
        SliceId tail = state.partition(BundleId(0)).slices.front();
        for(OccurrenceIndex k = 1; k <= 3; ++k)
            tail = split(test::target, problem, state, tail, {k, 2}).right;
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);

        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        EXPECT_EQ(4u, locations.size());
        EXPECT_EQ(x1, locations.at(A::operand(call, 1)));
        ASSERT_EQ(1u, transfers.splits.size());
        const ParallelTransfer expected{{GPR64Tagged, x1, x0},
                                        {GPR64Tagged, x1, x2}};
        EXPECT_TRUE(
            std::ranges::is_permutation(expected, transfers.splits.at(2)));
    }

    TEST(JitAllocationPublication, DifferentBundlesContributeOneParallelSwap)
    {
        const InstructionId use(2);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {2, Use, A::operand(use, 0), fixed(x1)}}},
                      {GPR64Tagged,
                       {{1, Def, A::result(InstructionId(1)), fixed(x1)},
                        {2, Use, A::operand(use, 1), fixed(x0)}}}},
                     {}});
        const auto result = assign(test::target, problem, uniform);
        ASSERT_TRUE(result);
        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        ASSERT_EQ(1u, transfers.splits.size());
        const ParallelTransfer expected{{GPR64Raw, x0, x1},
                                        {GPR64Tagged, x1, x0}};
        EXPECT_TRUE(
            std::ranges::is_permutation(expected, transfers.splits.at(2)));
    }

    TEST(JitAllocationPublication, IndependentDefinitionsAndIdentityNeedNoMoves)
    {
        const InstructionId op(1);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {2, Use, A::operand(op, 0), fixed(x0)}}},
                      {GPR64Raw, {{3, Def, A::result(op), fixed(x1)}}}},
                     {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        const auto parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {2, std::nullopt});
        split(test::target, problem, state, parts.left, {1, 2});
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);
        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        EXPECT_EQ(3u, locations.size());
        EXPECT_TRUE(transfers.splits.empty());
        EXPECT_TRUE(transfers.edges.empty());
    }

    TEST(JitAllocationPublication, DistinctAreasNeedSplitAndEdgeTransfers)
    {
        const auto incoming =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 32});
        const auto outgoing = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, 32});
        const auto def = A::result(InstructionId(0));
        const auto argument = A::edge_argument(BlockEdgeId(0), 0);
        const auto parameter = A::result(InstructionId(1));
        const auto problem =
            prepare({{{GPR64Tagged,
                       {{1, Def, def, fixed(incoming)},
                        {4, Use, argument, fixed(outgoing)}}},
                      {GPR64Tagged, {{7, Def, parameter, fixed(incoming)}}}},
                     {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        // Force distinct slices at the split and edge boundaries.
        const SliceId parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {2, std::nullopt});
        split(test::target, problem, state, parts.left, {1, 4});
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);

        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        EXPECT_EQ(locations.at(def), incoming);
        EXPECT_EQ(locations.at(argument), outgoing);
        EXPECT_EQ(locations.at(parameter), incoming);
        EXPECT_EQ(1u, transfers.splits.size());
        EXPECT_EQ(1u, transfers.edges.size());
    }

    TEST(JitAllocationPublication, LoopBackedgeSwapsOverlappingRanges)
    {
        const BlockEdgeId back(7);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {4, Use, A::edge_argument(back, 1), fixed(x0)}}},
                      {GPR64Raw,
                       {{1, Def, A::result(InstructionId(1)), fixed(x1)},
                        {4, Use, A::edge_argument(back, 0), fixed(x1)}}}},
                     {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
                      {{LiveRangeId(1), 1}, {LiveRangeId(0), 0}}}});
        ASSERT_EQ(2u, problem.bundles.size());
        const auto result = assign(test::target, problem, uniform);
        ASSERT_TRUE(result);
        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        ASSERT_EQ(1u, transfers.edges.size());
        const ParallelTransfer expected{{GPR64Raw, x0, x1}, {GPR64Raw, x1, x0}};
        EXPECT_TRUE(
            std::ranges::is_permutation(expected, transfers.edges.at(back)));
    }

    TEST(JitAllocationPublication, RepeatedArgumentsOmitOnlyTheCoalescedBinding)
    {
        const BlockEdgeId edge(3);
        const auto problem = prepare(
            {{{GPR64Tagged,
               {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                {4, Use, A::edge_argument(edge, 0), fixed(x0)},
                {4, Use, A::edge_argument(edge, 1), fixed(x0)},
                {4, Use, A::edge_argument(edge, 2), fixed(x0)}}},
              {GPR64Tagged, {{7, Def, A::result(InstructionId(1)), fixed(x0)}}},
              {GPR64Tagged, {{7, Def, A::result(InstructionId(2)), fixed(x1)}}},
              {GPR64Tagged,
               {{7, Def, A::result(InstructionId(3)), fixed(x2)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
              {{LiveRangeId(0), 2}, {LiveRangeId(2), 0}},
              {{LiveRangeId(0), 3}, {LiveRangeId(3), 0}}}});
        ASSERT_EQ(3u, problem.bundles.size());
        const auto result = assign(test::target, problem, uniform);
        ASSERT_TRUE(result);
        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        ASSERT_EQ(1u, transfers.edges.size());
        const ParallelTransfer expected{{GPR64Tagged, x0, x1},
                                        {GPR64Tagged, x0, x2}};
        EXPECT_TRUE(
            std::ranges::is_permutation(expected, transfers.edges.at(edge)));
    }

    TEST(JitAllocationPublication, SplitPackedEndpointsMoveOnlyOnTheirEdge)
    {
        const BlockEdgeId taken(4), other(5);
        const auto problem = prepare(
            {{{GPR64Raw,
               {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                {4, Use, A::edge_argument(taken, 0), fixed(x0)},
                {4, Use, A::edge_argument(other, 0), fixed(x0)}}},
              {GPR64Raw, {{7, Def, A::result(InstructionId(1)), fixed(x1)}}},
              {GPR64Raw, {{11, Def, A::result(InstructionId(2)), fixed(x0)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
              {{LiveRangeId(0), 2}, {LiveRangeId(2), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        const SliceId parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {3, std::nullopt});
        split(test::target, problem, state, parts.right, {4, std::nullopt});
        const auto result =
            assign(test::target, problem, uniform, std::move(state));
        ASSERT_TRUE(result);
        const auto [locations, transfers] =
            test::publish_and_check(problem, *result);
        EXPECT_TRUE(transfers.splits.empty());
        ASSERT_EQ(1u, transfers.edges.size());
        EXPECT_EQ((ParallelTransfer{{GPR64Raw, x0, x1}}),
                  transfers.edges.at(taken));
    }
}  // namespace cl::jit::regalloc
