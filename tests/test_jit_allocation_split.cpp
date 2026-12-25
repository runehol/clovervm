#include "jit/allocation/place.h"
#include "jit/allocation/split.h"
#include "jit/allocation/split_strategy.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        // Repeated Early uses, a Late use, then an input reused by a result.
        PackedProblem pack_example()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr InstructionId reuse(3);
            constexpr Frequency uniform[] = {{0, 1}};
            const LiveRangeScan scan{
                {{AllocationType::GPR64Raw,
                  {{1, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_register()},
                   {6, Use, A::operand(InstructionId(1), 0),
                    LocationRequirement::any_register()},
                   {6, Use, A::operand(InstructionId(1), 1),
                    LocationRequirement::any_register()},
                   {9, Use, A::operand(InstructionId(2), 0),
                    LocationRequirement::any_register()},
                   {12, Use, A::operand(reuse, 0),
                    LocationRequirement::any_register()}}},
                 {AllocationType::GPR64Raw,
                  {{13, Def, A::result(reuse),
                    LocationRequirement::any_register()},
                   {18, Use, A::operand(InstructionId(4), 0),
                    LocationRequirement::any_register()}}}},
                {{{LiveRangeId(0), 4}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), uniform);
        }

        // Change the boundary between two Early uses. The first use
        // still covers position 6 even if the cached source disappears.
        void check_corrupt_boundary(std::optional<Position> outgoing,
                                    Position incoming)
        {
            const PackedProblem problem = pack_example();
            AllocationState state =
                initial_allocation_state(test::target, problem, 0);
            const SliceId root = state.partition(BundleId(0)).slices.front();
            const auto [left, right] =
                split(test::target, problem, state, root, {2, 6});
            state.slices[left.value()].bounds.outgoing = outgoing;
            state.slices[right.value()].bounds.incoming = incoming;
            test::check_assignment(test::target, problem, state);
        }

        PackedProblem pack_with_gap()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr Frequency uniform[] = {{0, 1}};
            // Two intervals [0,13) and [15,19), including repeated Early uses,
            // a Late use and an independent Late definition after a gap.
            const LiveRangeScan scan{
                {{AllocationType::GPR64Raw,
                  {{0, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_register()},
                   {6, Use, A::operand(InstructionId(1), 0),
                    LocationRequirement::any_register()},
                   {6, Use, A::operand(InstructionId(1), 1),
                    LocationRequirement::any_register()},
                   {9, Use, A::operand(InstructionId(2), 0),
                    LocationRequirement::any_register()},
                   {12, Use, A::edge_argument(BlockEdgeId(0), 0),
                    LocationRequirement::any_register()}}},
                 {AllocationType::GPR64Raw,
                  {{15, Def, A::result(InstructionId(3)),
                    LocationRequirement::any_register()},
                   {18, Use, A::operand(InstructionId(4), 0),
                    LocationRequirement::any_register()}}}},
                {{{LiveRangeId(0), 4}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), uniform);
        }

        // Five block-local ranges with room for skipped blocks between them.
        LiveRangeScan chain_scan()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            LiveRangeScan scan;
            for(uint32_t i = 0; i < 5; ++i)
            {
                const Position start = 16 * i;
                scan.live_ranges.push_back(
                    {AllocationType::GPR64Raw,
                     {{start + 1, Def, A::result(InstructionId(i)),
                       LocationRequirement::any_register()},
                      {start + 6, Use, A::edge_argument(BlockEdgeId(i), 0),
                       LocationRequirement::any_register()}}});
                if(i != 0)
                    scan.connections.push_back(
                        {{LiveRangeId(i - 1), 1}, {LiveRangeId(i), 0}});
            }
            return scan;
        }

        PackedProblem pack_chain()
        {
            const LiveRangeScan scan = chain_scan();
            constexpr Frequency uniform[] = {{0, 1}};
            return finalize(test::target, scan, pack(scan), uniform);
        }

        void check_children(const SliceBounds &parent, const Cut &cut,
                            std::optional<Position> successor_incoming)
        {
            SCOPED_TRACE(::testing::Message() << "cut at index " << cut.index);
            const auto [left, right] = split_bounds(parent, cut);
            EXPECT_EQ(parent.begin_idx, left.begin_idx);
            EXPECT_EQ(cut.index, left.end_idx);
            EXPECT_EQ(cut.index, right.begin_idx);
            EXPECT_EQ(parent.end_idx, right.end_idx);
            EXPECT_EQ(parent.incoming, left.incoming);
            EXPECT_EQ(cut.transfer, right.incoming);
            // Reconstruct both outgoing points from the new neighbors.
            EXPECT_EQ(left.incoming == right.incoming ? std::nullopt
                                                      : right.incoming,
                      left.outgoing);
            EXPECT_EQ(right.incoming == successor_incoming ? std::nullopt
                                                           : successor_incoming,
                      right.outgoing);
        }

        std::vector<Cut> enumerate_cuts(const Bundle &bundle,
                                        const SliceBounds &bounds)
        {
            // Include out-of-slice indices, odd positions and points beyond
            // the last interval, as well as every cut without a transfer.
            std::vector<Cut> accepted;
            for(OccurrenceIndex k = 0; k <= bundle.occurrences.size() + 1; ++k)
            {
                if(legal_cut(bundle, bounds, {k, std::nullopt}))
                    accepted.push_back({k, std::nullopt});
                for(Position p = 0; p <= bundle.coverage.back().stop + 1; ++p)
                    if(legal_cut(bundle, bounds, {k, p}))
                        accepted.push_back({k, p});
            }
            return accepted;
        }

        void check_cuts(const Bundle &bundle, const SliceBounds &bounds,
                        const std::vector<Cut> &expected)
        {
            SCOPED_TRACE(::testing::Message() << "slice [" << bounds.begin_idx
                                              << ", " << bounds.end_idx << ")");
            const auto accepted = enumerate_cuts(bundle, bounds);
            EXPECT_EQ(expected, accepted);
            // These fixtures have no repeated incoming point after the parent.
            for(const Cut &cut: accepted)
                check_children(bounds, cut, bounds.outgoing);
            const auto fallback = find_cut(bundle, bounds);
            EXPECT_EQ(!accepted.empty(), fallback.has_value());
            if(fallback)
                EXPECT_TRUE(legal_cut(bundle, bounds, *fallback));
        }
    }  // namespace

    TEST(JitAllocationSplit, ReferenceCheckerRejectsCorruptBoundaries)
    {
        EXPECT_FATAL_FAILURE(check_corrupt_boundary(std::nullopt, 6),
                             "inconsistent cached outgoing point");
        EXPECT_FATAL_FAILURE(check_corrupt_boundary(5, 5),
                             "odd incoming point");
        EXPECT_FATAL_FAILURE(
            check_corrupt_boundary(4, 4),
            "incoming point precedes prior occurrence or transfer");
    }

    TEST(JitAllocationSplit, OccurrenceOwnersFollowActivePartition)
    {
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const BundleId id(0);
        const auto &ids = state.partition(id).slices;
        const auto check_owners = [&] {
            OccurrenceIndex index = 0;
            for(SliceId owner: ids)
            {
                const SliceBounds &bounds = state.slice(owner).bounds;
                ASSERT_EQ(index, bounds.begin_idx);
                for(; index < bounds.end_idx; ++index)
                    EXPECT_EQ(owner, state.owning_slice({id, index}));
            }
            EXPECT_EQ(problem.bundle(id).occurrences.size(), index);
        };
        check_owners();
        // Separate the definitions, isolate two consecutive empty slices
        // before occurrence 1, then separate the repeated uses at 6.
        const auto apply = [&](SliceId parent, Cut cut) {
            const SplitResult children =
                split(test::target, problem, state, parent, cut);
            test::check_assignment(test::target, problem, state);
            check_owners();
            return children;
        };
        const SplitResult ranges = apply(ids.front(), {5, std::nullopt});
        const SplitResult first = apply(ranges.left, {1, 2});
        const SplitResult bridge = apply(first.right, {1, 6});
        apply(bridge.left, {1, 4});
        apply(bridge.right, {2, 6});
    }

    TEST(JitAllocationSplit, ReplaceParentAndKeepRetiredIdsReadable)
    {
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto &ids = state.partition(BundleId(0)).slices;
        const SliceId root = ids.front();
        const SplitResult first =
            split(test::target, problem, state, root, {5, std::nullopt});
        test::check_assignment(test::target, problem, state);
        ASSERT_EQ(2u, ids.size());
        EXPECT_EQ(first.left, ids.front());
        EXPECT_EQ(first.right, ids.back());
        EXPECT_FALSE(state.slice(first.left).bounds.outgoing);
        EXPECT_FALSE(state.slice(first.right).bounds.incoming);
        const PhysicalLocation x0 = PhysicalLocation::reg(test::gprs[0]);
        place(state, problem, first.right, FreePlacement{x0, 0});
        test::check_assignment(test::target, problem, state);

        // Split the first slice, then the middle, reusing the incoming point.
        const SplitResult second =
            split(test::target, problem, state, first.left, {1, 6});
        test::check_assignment(test::target, problem, state);
        const SplitResult third =
            split(test::target, problem, state, second.right, {2, 6});
        test::check_assignment(test::target, problem, state);
        const BundlePartition expected{
            {second.left, third.left, third.right, first.right}};
        EXPECT_EQ(expected.slices, ids);
        EXPECT_EQ(x0, state.slice_assignment(first.right));
        EXPECT_FALSE(state.slice_assignment(third.left));
        EXPECT_FALSE(state.slice_assignment(third.right));
        EXPECT_EQ(6u, state.slice(second.left).bounds.outgoing);
        const Slice &use = state.slice(third.left);
        EXPECT_EQ(6u, use.bounds.incoming);
        EXPECT_FALSE(use.bounds.outgoing);
        EXPECT_EQ(6u, state.slice(third.right).bounds.incoming);
        EXPECT_FALSE(use.splittable);
        EXPECT_EQ(EvictionRank::UnsplittableHalfInstruction,
                  use.eviction_priority.rank);
        EXPECT_EQ(7u, state.slices.size());
        EXPECT_EQ(7u, state.slice(root).bounds.end_idx);
        EXPECT_EQ(5u, state.slice(second.right).bounds.end_idx);
    }

    TEST(JitAllocationSplit, SplitEmptySliceBetweenTwoTransfers)
    {
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto &ids = state.partition(BundleId(0)).slices;
        const SplitResult first =
            split(test::target, problem, state, ids.front(), {1, 2});
        test::check_assignment(test::target, problem, state);
        const SplitResult last =
            split(test::target, problem, state, first.right, {1, 6});
        test::check_assignment(test::target, problem, state);
        const SplitResult middle =
            split(test::target, problem, state, last.left, {1, 4});
        test::check_assignment(test::target, problem, state);
        const BundlePartition expected{
            {first.left, middle.left, middle.right, last.right}};
        EXPECT_EQ(expected.slices, ids);
        for(const SliceId id: {middle.left, middle.right})
        {
            const Slice &s = state.slice(id);
            EXPECT_EQ(1u, s.bounds.begin_idx);
            EXPECT_EQ(1u, s.bounds.end_idx);
            EXPECT_FALSE(s.splittable);
            EXPECT_TRUE(std::get<LocationRequirement>(s.requirement).kind() ==
                        LocationRequirement::Kind::AnyLocation);
        }
        const SliceCoverage &left = state.slice(middle.left).coverage;
        const SliceCoverage &right = state.slice(middle.right).coverage;
        EXPECT_EQ(2u, left.start);
        EXPECT_EQ(4u, left.stop);
        EXPECT_EQ(4u, right.start);
        EXPECT_EQ(6u, right.stop);
    }

    TEST(JitAllocationSplit, LocateSecondEmptySliceWithSameBeginIndex)
    {
        using A = OccurrenceAnchor;
        constexpr Frequency uniform[] = {{0, 1}};
        const LiveRangeScan scan{
            {{AllocationType::GPR64Raw,
              {{1, OccurrenceKind::Def, A::result(InstructionId(0)),
                LocationRequirement::any_register()},
               {10, OccurrenceKind::Use, A::operand(InstructionId(1), 0),
                LocationRequirement::any_register()}}}},
            {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), uniform);
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto &ids = state.partition(BundleId(0)).slices;
        const SplitResult first =
            split(test::target, problem, state, ids.front(), {1, 2});
        test::check_assignment(test::target, problem, state);
        const SplitResult second =
            split(test::target, problem, state, first.right, {1, 6});
        test::check_assignment(test::target, problem, state);
        const SplitResult third =
            split(test::target, problem, state, second.right, {1, 10});
        test::check_assignment(test::target, problem, state);

        // Both empty slices own [1, 1). Only the second receives at 6.
        ASSERT_TRUE(can_split(problem, state, second.left, {1, 4}));
        ASSERT_TRUE(can_split(problem, state, third.left, {1, 8}));
        const SplitResult middle =
            split(test::target, problem, state, third.left, {1, 8});
        test::check_assignment(test::target, problem, state);
        const BundlePartition expected{
            {first.left, second.left, middle.left, middle.right, third.right}};
        EXPECT_EQ(expected.slices, ids);
        EXPECT_FALSE(can_split(problem, state, third.left, {1, 8}));
    }

    TEST(JitAllocationSplit, RejectionDoesNotChangeState)
    {
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto &ids = state.partition(BundleId(0)).slices;
        const SliceId root = ids.front();
        const SplitResult children =
            split(test::target, problem, state, root, {2, 6});
        test::check_assignment(test::target, problem, state);
        place(state, problem, children.left,
              FreePlacement{PhysicalLocation::reg(test::gprs[0]), 0});
        test::check_assignment(test::target, problem, state);
        const auto partition = ids;
        const auto assignments = state.slice_assignments;
        const auto reject = [&](SliceId id, Cut cut) {
            EXPECT_FALSE(can_split(problem, state, id, cut));
            test::check_assignment(test::target, problem, state);
            EXPECT_EQ(partition, ids);
            EXPECT_EQ(assignments, state.slice_assignments);
            EXPECT_EQ(assignments.size(), state.slices.size());
        };
        reject(SliceId(3), {1, 6});
        // The retired root and its active left child have the same key.
        reject(root, {1, 6});
        reject(children.left, {1, 6});
        reject(children.right, {3, 7});
        // The assigned left child still supplies both receivers at 6.
        ASSERT_TRUE(can_split(problem, state, children.right, {3, 6}));
        const SplitResult result =
            split(test::target, problem, state, children.right, {3, 6});
        test::check_assignment(test::target, problem, state);
        EXPECT_FALSE(state.slice(result.left).bounds.outgoing);
        EXPECT_EQ(6u, state.slice(result.right).bounds.incoming);
    }

    TEST(JitAllocationSplit, ArbitraryCutsRespectOccurrenceTiming)
    {
        const PackedProblem problem = pack_example();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &b = problem.bundles.front();
        // Index 2 separates repeated uses. Index 5 starts a new definition.
        check_cuts(b, {0, 7, std::nullopt, std::nullopt},
                   {{1, 2},
                    {1, 4},
                    {1, 6},
                    {2, 6},
                    {3, 6},
                    {3, 8},
                    {4, 8},
                    {4, 10},
                    {4, 12},
                    {5, std::nullopt},
                    {6, 14},
                    {6, 16},
                    {6, 18}});
        check_cuts(b, {1, 3, 6, 8}, {{2, 6}, {3, 6}});
        check_cuts(b, {4, 6, 12, 18}, {{5, std::nullopt}, {6, 14}, {6, 16}});
    }

    TEST(JitAllocationSplit, RepeatedReceiversShareOneSource)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        constexpr InstructionId call(1);
        constexpr Frequency uniform[] = {{0, 1}};
        const LiveRangeScan scan{{{AllocationType::GPR64Raw,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::any_register()},
                                    {4, Use, A::operand(call, 0),
                                     LocationRequirement::any_register()},
                                    {4, Use, A::operand(call, 1),
                                     LocationRequirement::any_register()},
                                    {4, Use, A::operand(call, 2),
                                     LocationRequirement::any_register()}}}},
                                 {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), uniform);
        const Bundle &b = problem.bundles.front();
        // The last use already receives at 4. Split the source at 4 again.
        const SliceBounds source{0, 3, std::nullopt, 4};
        ASSERT_TRUE(legal_cut(b, source, {1, 4}));
        check_children(source, {1, 4}, 4);
        const SliceBounds receiver = split_bounds(source, {1, 4}).right;
        // Its successor still receives at 4 even though the cache is empty.
        ASSERT_FALSE(receiver.outgoing);
        ASSERT_TRUE(legal_cut(b, receiver, {2, 4}));
        check_children(receiver, {2, 4}, 4);
    }

    TEST(JitAllocationSplit, OuterCutsRequireStrictEndpointOrder)
    {
        const PackedProblem problem = pack_example();
        const Bundle &b = problem.bundles.front();
        check_cuts(b, {1, 1, 2, 6}, {{1, 4}});
        check_cuts(b, {1, 1, 2, 4}, {});
        check_cuts(b, {0, 1, std::nullopt, 6}, {{1, 2}, {1, 4}});
        check_cuts(b, {0, 1, std::nullopt, 2}, {});
        // The same Early point can separate either side of the Late use.
        check_cuts(b, {3, 4, 6, 10}, {{3, 8}, {4, 8}});
        check_cuts(b, {3, 4, 8, 10}, {{4, 8}});
        check_cuts(b, {4, 5, 12, std::nullopt}, {});
    }

    TEST(JitAllocationSplit, CursorMatchesExhaustiveCutsForAdvancesAndJumps)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        const SliceBounds cases[] = {
            {0, 7, {}, {}}, {0, 1, {}, 6},  {1, 1, 2, 6},   {1, 1, 2, 4},
            {1, 3, 2, 8},   {1, 3, 6, 8},   {2, 4, 6, 12},  {3, 4, 6, 8},
            {3, 4, 8, 10},  {4, 5, 12, {}}, {4, 6, 12, 18}, {6, 7, 14, {}}};
        for(const SliceBounds &bounds: cases)
        {
            const auto cuts = enumerate_cuts(bundle, bounds);
            CutCursor cursor(bundle, bounds);
            for(Position p = 0; p <= bundle.coverage.back().stop + 1; ++p)
            {
                SCOPED_TRACE(::testing::Message()
                             << bounds.begin_idx << ".." << bounds.end_idx
                             << " at " << p);
                std::optional<Cut> expected;
                Position best = UINT64_MAX;
                for(const Cut &cut: cuts)
                {
                    const auto right = split_bounds(bounds, cut).right;
                    const Position start = slice_coverage(bundle, right).start;
                    if(start >= p && start < best)
                    {
                        best = start;
                        expected = cut;
                    }
                }
                EXPECT_EQ(expected, cursor.advance_to(p));
                EXPECT_EQ(expected, cursor.advance_to(p));
                EXPECT_EQ(expected, CutCursor(bundle, bounds).advance_to(p));
            }
            EXPECT_FALSE(cursor.advance_to(UINT64_MAX));
        }
    }

    TEST(JitAllocationSplit, CursorJumpsToLateDefinitionAndReusesUseIndex)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        CutCursor cursor(bundle, {0, 7, {}, {}});
        EXPECT_EQ((Cut{1, 2}), cursor.advance_to(0));
        EXPECT_EQ((Cut{5, std::nullopt}), cursor.advance_to(13));
        EXPECT_EQ((Cut{6, 14}), cursor.advance_to(14));
        EXPECT_EQ((Cut{6, 16}), cursor.advance_to(15));
        EXPECT_EQ((Cut{6, 18}), cursor.advance_to(18));
        EXPECT_FALSE(cursor.advance_to(19));
    }

    TEST(JitAllocationSplit, EarliestAvailableMatchesExhaustiveOccupancy)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        const SliceBounds cases[] = {{0, 1, {}, 6}, {1, 3, 2, 8},
                                     {3, 6, 8, 14}, {5, 7, {}, {}},
                                     {3, 4, 6, 8},  {4, 5, 12, {}}};
        for(const SliceBounds &bounds: cases)
        {
            const Slice slice =
                make_slice(test::target, problem, BundleId(0), bounds);
            const auto &coverage = slice.coverage;
            const auto cuts = enumerate_cuts(bundle, bounds);
            EXPECT_FALSE(earliest_available(bundle, slice, {}));
            // Each bit represents one occupied position. Nonzero masks
            // give failed probes, with adjacent bits owned independently.
            const Position width = coverage.stop - coverage.start;
            ASSERT_LE(width, 6u);
            const uint32_t limit = 1u << width;
            for(uint32_t a = 1; a < limit; ++a)
                for(uint32_t b = 1; b < limit; ++b)
                {
                    SCOPED_TRACE(::testing::Message()
                                 << bounds.begin_idx << ".." << bounds.end_idx
                                 << " masks " << a << ", " << b);
                    OccupancyTable occupancy;
                    const auto conflict = [&](PhysicalRegister reg,
                                              uint32_t mask) {
                        const auto location = PhysicalLocation::reg(reg);
                        auto &entries = occupancy.get_or_create(location);
                        for(uint32_t i = 0; i < width; ++i)
                            if(mask & (1u << i))
                            {
                                const Position p = coverage.start + i;
                                entries.push_back({{p, p + 1}, SliceId(i)});
                            }
                        return std::get<ConflictProbe>(
                            probe(bundle, coverage, occupancy, location));
                    };
                    std::array probes{conflict(test::gprs[0], a),
                                      conflict(test::gprs[1], b)};
                    std::optional<Cut> expected;
                    for(const Cut &cut: cuts)
                    {
                        const auto right = split_bounds(bounds, cut).right;
                        const Position start =
                            slice_coverage(bundle, right).start;
                        if((a & b & (1u << (start - coverage.start))) == 0)
                        {
                            expected = cut;
                            break;
                        }
                    }
                    EXPECT_EQ(expected,
                              earliest_available(bundle, slice, probes));
                }
        }
    }

    TEST(JitAllocationSplit, EarliestAvailableSkipsGapAndIgnoresStackCells)
    {
        const PackedProblem problem = pack_with_gap();
        const Bundle &bundle = problem.bundles.front();
        const Slice slice =
            make_slice(test::target, problem, BundleId(0), {0, 7, {}, {}});
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        OccupancyTable occupancy;
        occupancy.get_or_create(cell) = {{{0, 1}, SliceId(0)}};
        occupancy.get_or_create(x0) = {{{0, 5}, SliceId(1)},
                                       {{5, 14}, SliceId(2)},
                                       {{16, 19}, SliceId(3)}};
        const auto conflict = [&](PhysicalLocation location) {
            return std::get<ConflictProbe>(
                probe(bundle, slice.coverage, occupancy, location));
        };
        std::array stack_only{conflict(cell)};
        EXPECT_FALSE(earliest_available(bundle, slice, stack_only));
        std::array probes{conflict(cell), conflict(x0)};
        // The first free covered position is the Late definition at 15.
        // The next conflict at 16 does not invalidate the cut.
        EXPECT_EQ((Cut{5, std::nullopt}),
                  earliest_available(bundle, slice, probes));
        EXPECT_EQ(16u, probes[1].current.interval.start);
    }

    TEST(JitAllocationSplit, LongestFreePrefixMatchesEveryLegalCut)
    {
        const PackedProblem problem = pack_with_gap();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &bundle = problem.bundles.front();
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        const SliceBounds cases[] = {
            {0, 7, {}, {}}, {0, 1, {}, 6}, {1, 3, 2, 8},  {2, 4, 6, 12},
            {3, 4, 6, 8},   {3, 7, 8, {}}, {6, 7, 16, {}}};
        for(const SliceBounds &bounds: cases)
        {
            const Slice slice =
                make_slice(test::target, problem, BundleId(0), bounds);
            const auto &coverage = slice.coverage;
            EXPECT_FALSE(longest_free_prefix(bundle, slice, {}));

            const auto cuts = enumerate_cuts(bundle, bounds);
            std::vector<Position> positions;
            for(IntervalIndex i = coverage.first_interval;
                i <= coverage.last_interval; ++i)
            {
                const Interval interval = coverage.interval(bundle, i);
                for(Position p = interval.start; p < interval.stop; ++p)
                    positions.push_back(p);
            }
            for(Position a: positions)
                for(Position b: positions)
                {
                    SCOPED_TRACE(::testing::Message()
                                 << bounds.begin_idx << ".." << bounds.end_idx
                                 << " conflicts " << a << ", " << b);
                    OccupancyTable occupancy;
                    occupancy.get_or_create(x0).push_back(
                        {{a, a + 1}, SliceId(0)});
                    occupancy.get_or_create(x1).push_back(
                        {{b, b + 1}, SliceId(1)});
                    occupancy.get_or_create(cell).push_back(
                        {{coverage.stop - 1, coverage.stop}, SliceId(2)});
                    const auto conflict = [&](PhysicalLocation location) {
                        return std::get<ConflictProbe>(
                            probe(bundle, coverage, occupancy, location));
                    };
                    const std::array probes{conflict(x0), conflict(x1),
                                            conflict(cell)};
                    std::optional<Cut> expected;
                    for(const Cut &cut: cuts)
                    {
                        const auto left = slice_coverage(
                            bundle, split_bounds(bounds, cut).left);
                        for(PhysicalLocation reg: {x0, x1})
                            if(std::holds_alternative<FreePlacement>(
                                   probe(bundle, left, occupancy, reg)))
                                expected = cut;
                    }
                    EXPECT_EQ(expected,
                              longest_free_prefix(bundle, slice, probes));
                }
        }
    }

    TEST(JitAllocationSplit, LoopCutsVisitSuccessivelyColderBoundaries)
    {
        using enum Direction;
        const PackedProblem problem = pack_chain();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &bundle = problem.bundles.front();
        const SliceBounds whole{0, 10, {}, {}};
        constexpr Frequency frequencies[] = {
            {0, 1}, {16, 10}, {32, 100}, {48, 10}, {64, 1}};
        // No transfer at the alternatives, even though the baseline has one.
        LoopCutCursor earlier(bundle, whole, {5, 36}, frequencies, Earlier);
        EXPECT_EQ((Cut{4, {}}), earlier.next());
        EXPECT_EQ((Cut{2, {}}), earlier.next());
        EXPECT_FALSE(earlier.next());
        LoopCutCursor later(bundle, whole, {5, 36}, frequencies, Later);
        EXPECT_EQ((Cut{6, {}}), later.next());
        EXPECT_EQ((Cut{8, {}}), later.next());
        EXPECT_FALSE(later.next());

        // At the boundary itself, start each walk in its adjacent block.
        const SliceBounds middle{2, 8, {}, {}};
        LoopCutCursor left(bundle, middle, {4, {}}, frequencies, Earlier);
        EXPECT_FALSE(left.next());
        LoopCutCursor right(bundle, middle, {4, {}}, frequencies, Later);
        EXPECT_EQ((Cut{6, {}}), right.next());
        EXPECT_FALSE(right.next());
        // An outer cut can leave no occurrences on the requested side.
        const SliceBounds clipped{1, 9, 2, 68};
        EXPECT_FALSE(
            LoopCutCursor(bundle, clipped, {1, 4}, frequencies, Earlier)
                .next());
        EXPECT_FALSE(
            LoopCutCursor(bundle, clipped, {9, 66}, frequencies, Later).next());
    }

    TEST(JitAllocationSplit, LoopCutsSkipDuplicateGapsAndHotterDetours)
    {
        using enum Direction;
        const PackedProblem problem = pack_chain();
        const Bundle &bundle = problem.bundles.front();
        const SliceBounds whole{0, 10, {}, {}};
        // Two drops in each gap next to the middle block. Re-entering
        // frequency 10 after a hotter detour is not another new low.
        constexpr Frequency frequencies[] = {{0, 1},     {16, 10},  {24, 100},
                                             {32, 1000}, {40, 100}, {48, 10},
                                             {56, 100},  {60, 10}};
        LoopCutCursor earlier(bundle, whole, {5, 36}, frequencies, Earlier);
        EXPECT_EQ((Cut{4, {}}), earlier.next());
        EXPECT_EQ((Cut{2, {}}), earlier.next());
        EXPECT_FALSE(earlier.next());
        LoopCutCursor later(bundle, whole, {5, 36}, frequencies, Later);
        EXPECT_EQ((Cut{6, {}}), later.next());
        EXPECT_FALSE(later.next());
        EXPECT_FALSE(later.next());
    }

    TEST(JitAllocationSplit, CutCostMatchesFullConnectionScan)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        constexpr Frequency frequencies[] = {{0, 1}, {4, 10}, {16, 1}};
        const LiveRangeId a(0), b(1), c(2), d(3), result(4), external(5);
        const auto def = [](uint32_t id, Position p) {
            return Occurrence{p, Def, A::result(InstructionId(id)),
                              LocationRequirement::any_location()};
        };
        const auto arg = [](uint32_t edge, Position p) {
            return Occurrence{p, Use, A::edge_argument(BlockEdgeId(edge), 0),
                              LocationRequirement::any_location()};
        };
        // A enters the B/C loop, B exits to D, and D reuses its parameter.
        // Another argument feeding B overlaps A and cannot join the bundle.
        const LiveRangeScan scan{{{GPR64Raw, {def(0, 1), arg(0, 2)}},
                                  {GPR64Raw, {def(1, 5), arg(1, 8), arg(2, 8)}},
                                  {GPR64Raw, {def(2, 11), arg(3, 14)}},
                                  {GPR64Raw,
                                   {def(3, 17),
                                    {20, Use, A::operand(InstructionId(4), 0),
                                     LocationRequirement::any_register()}}},
                                  {GPR64Raw, {def(4, 21)}},
                                  {GPR64Raw, {def(5, 1), arg(4, 2)}}},
                                 {{{a, 1}, {b, 0}, 1},
                                  {{b, 1}, {c, 0}, 10},
                                  {{b, 2}, {d, 0}, 1},
                                  {{c, 1}, {b, 0}, 10},
                                  {{d, 1}, {result, 0}, 1},
                                  {{external, 1}, {b, 0}, 1}}};
        ASSERT_TRUE(well_formed(test::target, scan));
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        ASSERT_EQ(2u, problem.bundles.size());
        const BundleId id(0);
        const Bundle &bundle = problem.bundle(id);
        ASSERT_EQ(10u, bundle.occurrences.size());
        const Slice whole =
            make_slice(test::target, problem, id, {0, 10, {}, {}});
        EXPECT_EQ(1u, cut_cost(bundle, whole, {2, {}}, frequencies));
        EXPECT_EQ(21u, cut_cost(bundle, whole, {5, {}}, frequencies));
        EXPECT_EQ(1u, cut_cost(bundle, whole, {9, {}}, frequencies));

        // Use the original anchors and connections, independent of the
        // packed incident tables. Check every cut before and after a split.
        const auto check = [&](const Slice &slice) {
            for(const Cut &cut: enumerate_cuts(bundle, slice.bounds))
            {
                const auto [left, right] = split_bounds(slice.bounds, cut);
                const auto contains = [&](const SliceBounds &child,
                                          LiveRangeOccurrence ref) {
                    const auto anchor = scan.occurrence(ref).anchor;
                    for(OccurrenceIndex i = child.begin_idx; i < child.end_idx;
                        ++i)
                        if(bundle.occurrences[i].anchor == anchor)
                            return true;
                    return false;
                };
                uint64_t expected = 0;
                if(cut.transfer)
                    for(const Frequency &entry: frequencies)
                        if(entry.start <= *cut.transfer)
                            expected = entry.frequency;
                for(const Connection &connection: scan.connections)
                {
                    const auto [from, to, frequency] = connection;
                    if((contains(left, from) && contains(right, to)) ||
                       (contains(right, from) && contains(left, to)))
                        expected += frequency;
                }
                EXPECT_EQ(expected, cut_cost(bundle, slice, cut, frequencies));
            }
        };
        check(whole);
        for(const Cut &cut: enumerate_cuts(bundle, whole.bounds))
        {
            const auto [left, right] = split_bounds(whole.bounds, cut);
            check(make_slice(test::target, problem, id, left));
            check(make_slice(test::target, problem, id, right));
        }
    }

    TEST(JitAllocationSplit, ConstraintsAndPressurePreferTheSameColderEntry)
    {
        constexpr Frequency frequencies[] = {
            {0, 1}, {16, 10}, {32, 100}, {48, 10}, {64, 1}};
        LiveRangeScan scan = chain_scan();
        scan.connections[1].frequency = scan.connections[2].frequency = 10;
        const SliceBounds bounds{0, 10, {}, {}};
        const BundleId id(0);
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundle(id);
        const Slice slice = make_slice(test::target, problem, id, bounds);
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        OccupancyTable occupancy;
        occupancy.get_or_create(x0).push_back({{38, 39}, SliceId(0)});
        std::array conflicts{std::get<ConflictProbe>(
            probe(bundle, slice.coverage, occupancy, x0))};
        ASSERT_EQ((Cut{5, 38}), longest_free_prefix(bundle, slice, conflicts));
        EXPECT_EQ((Cut{2, {}}),
                  pressure_cut(bundle, slice, conflicts, frequencies));

        scan.live_ranges[0].occurrences[0].requirement =
            LocationRequirement::fixed(x0);
        scan.live_ranges[2].occurrences[1].requirement =
            LocationRequirement::fixed(PhysicalLocation::reg(test::gprs[1]));
        const auto fixed =
            finalize(test::target, scan, pack(scan), frequencies);
        const Slice incompatible = make_slice(test::target, fixed, id, bounds);
        ASSERT_EQ(5u, std::get<Incompatible>(incompatible.requirement).index);
        const Cut chosen =
            constraint_cut(fixed.bundle(id), incompatible, frequencies);
        EXPECT_EQ((Cut{2, {}}), chosen);
        EXPECT_TRUE(std::holds_alternative<LocationRequirement>(
            make_slice(test::target, fixed, id,
                       split_bounds(bounds, chosen).left)
                .requirement));
    }

    TEST(JitAllocationSplit, LoopExitsRequireAvailabilityAndPreferEarlierTies)
    {
        constexpr Frequency frequencies[] = {
            {0, 1}, {16, 10}, {32, 100}, {48, 10}, {64, 1}};
        LiveRangeScan scan = chain_scan();
        scan.connections[1].frequency = scan.connections[2].frequency = 10;
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundle(BundleId(0));
        const Slice slice =
            make_slice(test::target, problem, BundleId(0), {0, 10, {}, {}});
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        // Try every pair of occupancies at both exits. The first free
        // position inside the loop is 36. Neither exit is free in all cases.
        for(unsigned a = 0; a < 4; ++a)
            for(unsigned b = 0; b < 4; ++b)
            {
                OccupancyTable occupancy;
                const auto conflict = [&](PhysicalLocation reg, unsigned mask) {
                    auto &entries = occupancy.get_or_create(reg);
                    entries.push_back({{1, 35}, SliceId(0)});
                    if(mask & 1)
                        entries.push_back({{49, 50}, SliceId(1)});
                    if(mask & 2)
                        entries.push_back({{65, 66}, SliceId(2)});
                    return std::get<ConflictProbe>(
                        probe(bundle, slice.coverage, occupancy, reg));
                };
                std::array probes{conflict(x0, a), conflict(x1, b)};
                Cut expected{5, 36};
                if(!(a & b & 2))
                    expected = {8, {}};
                else if(!(a & b & 1))
                    expected = {6, {}};
                EXPECT_EQ(expected,
                          pressure_cut(bundle, slice, probes, frequencies));
            }
        // Equal connection costs leave the earliest viable exit in place.
        const auto tied = pack_chain();
        const Slice other =
            make_slice(test::target, tied, BundleId(0), slice.bounds);
        OccupancyTable occupancy;
        occupancy.get_or_create(x0).push_back({{1, 35}, SliceId(0)});
        std::array probes{std::get<ConflictProbe>(
            probe(tied.bundle(BundleId(0)), other.coverage, occupancy, x0))};
        EXPECT_EQ((Cut{6, {}}), pressure_cut(tied.bundle(BundleId(0)), other,
                                             probes, frequencies));
    }

    TEST(JitAllocationSplit, LoopBisectionMatchesAllCutsOnNestedChain)
    {
        constexpr Frequency frequencies[] = {
            {0, 1}, {16, 10}, {32, 100}, {48, 10}, {64, 1}};
        LiveRangeScan scan = chain_scan();
        scan.connections[1].frequency = scan.connections[2].frequency = 10;
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundle(BundleId(0));
        const SliceBounds cases[] = {
            {0, 10, {}, {}}, {1, 10, 2, {}}, {0, 9, {}, 68}, {2, 8, {}, {}}};
        for(const SliceBounds &bounds: cases)
        {
            const Slice slice =
                make_slice(test::target, problem, BundleId(0), bounds);
            const Cut chosen = pressure_cut(bundle, slice, {}, frequencies);
            ASSERT_TRUE(legal_cut(bundle, bounds, chosen));
            const auto score = [&](Cut cut) {
                const auto left = cut.index - bounds.begin_idx;
                const auto right = bounds.end_idx - cut.index;
                return std::pair{cut_cost(bundle, slice, cut, frequencies),
                                 std::max(left, right) - std::min(left, right)};
            };
            for(Cut cut: enumerate_cuts(bundle, bounds))
                EXPECT_LE(score(chosen), score(cut));
        }
    }

    TEST(JitAllocationSplit, PressurePrefersPrefixThenAvailabilityThenBisection)
    {
        constexpr Frequency uniform[] = {{0, 1}};
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        const Slice slice =
            make_slice(test::target, problem, BundleId(0), {0, 7, {}, {}});
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto choose = [&](Interval occupied) {
            OccupancyTable occupancy;
            occupancy.get_or_create(x0).push_back({occupied, SliceId(0)});
            std::array conflicts{std::get<ConflictProbe>(
                probe(bundle, slice.coverage, occupancy, x0))};
            return pressure_cut(bundle, slice, conflicts, uniform);
        };

        // A right child could start at 2, but the prefix takes precedence.
        EXPECT_EQ((Cut{4, 10}), choose({11, 13}));
        EXPECT_EQ((Cut{4, 12}), choose({1, 11}));
        EXPECT_EQ((Cut{3, 8}), choose({1, 19}));
        EXPECT_EQ((Cut{3, 8}), pressure_cut(bundle, slice, {}, uniform));

        // The midpoint is relative to the slice. Here it separates values.
        const Slice tail =
            make_slice(test::target, problem, BundleId(0), {4, 7, 12, {}});
        EXPECT_EQ((Cut{5, std::nullopt}),
                  pressure_cut(bundle, tail, {}, uniform));
        const Slice def =
            make_slice(test::target, problem, BundleId(0), {5, 6, {}, 18});
        EXPECT_EQ((Cut{6, 14}), pressure_cut(bundle, def, {}, uniform));
    }

    TEST(JitAllocationSplit, PressureMinimizesRetainedSingletonCoverage)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        constexpr Frequency uniform[] = {{0, 1}};
        for(Position use: {8u, 9u})
        {
            const LiveRangeScan scan{
                {{AllocationType::GPR64Raw,
                  {{1, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_register()},
                   {use, Use, A::operand(InstructionId(1), 0),
                    LocationRequirement::any_register()},
                   {16, Use, A::operand(InstructionId(2), 0),
                    LocationRequirement::any_register()}}}},
                {}};
            const PackedProblem problem =
                finalize(test::target, scan, pack(scan), uniform);
            const Bundle &bundle = problem.bundles.front();
            for(Position incoming = 2; incoming <= 8; incoming += 2)
                for(Position outgoing = 8; outgoing <= 16; outgoing += 2)
                {
                    if(incoming == outgoing)
                        continue;
                    SCOPED_TRACE(::testing::Message()
                                 << incoming << ".." << outgoing << " use "
                                 << use);
                    const SliceBounds bounds{1, 2, incoming, outgoing};
                    const Slice slice =
                        make_slice(test::target, problem, BundleId(0), bounds);
                    ASSERT_TRUE(slice.splittable);
                    // Enumerate all legal transfers, measuring the child
                    // retaining the use. Prefer the left trim on ties.
                    std::optional<Cut> expected;
                    Position best = UINT64_MAX;
                    for(const Cut &cut: enumerate_cuts(bundle, bounds))
                    {
                        const auto [left, right] = split_bounds(bounds, cut);
                        const auto &retained = cut.index == 1 ? right : left;
                        const Position length =
                            slice_coverage(bundle, retained).length(bundle);
                        if(length < best)
                        {
                            best = length;
                            expected = cut;
                        }
                    }
                    EXPECT_EQ(expected,
                              pressure_cut(bundle, slice, {}, uniform));
                }
        }
    }

    TEST(JitAllocationSplit, ConstraintCutsKeepLongestCompatiblePrefixes)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        const auto x0 =
            LocationRequirement::fixed(PhysicalLocation::reg(test::gprs[0]));
        const auto x1 =
            LocationRequirement::fixed(PhysicalLocation::reg(test::gprs[1]));
        constexpr InstructionId reuse(3);
        constexpr Frequency uniform[] = {{0, 1}};
        const LiveRangeScan scan{
            {{AllocationType::GPR64Raw,
              {{1, Def, A::result(InstructionId(0)), x0},
               {6, Use, A::operand(InstructionId(1), 0),
                LocationRequirement::any_register()},
               {6, Use, A::operand(InstructionId(1), 1), x1},
               {9, Use, A::operand(InstructionId(2), 0), x0},
               {12, Use, A::operand(reuse, 0),
                LocationRequirement::any_register()}}},
             {AllocationType::GPR64Raw, {{13, Def, A::result(reuse), x1}}}},
            {{{LiveRangeId(0), 4}, {LiveRangeId(1), 0}}}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), uniform);
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &bundle = problem.bundles.front();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        SliceId parent = state.partition(BundleId(0)).slices.front();

        // Separate repeated Early uses, then transfer at Early for a Late
        // use, then separate independent definitions without a transfer.
        for(const Cut expected: {Cut{2, 6}, Cut{3, 8}, Cut{5, std::nullopt}})
        {
            const Slice &slice = state.slice(parent);
            ASSERT_TRUE(
                std::holds_alternative<Incompatible>(slice.requirement));
            const Cut cut = constraint_cut(bundle, slice, uniform);
            ASSERT_EQ(expected, cut);
            ASSERT_TRUE(legal_cut(bundle, slice.bounds, cut));
            const auto [left, right] =
                split(test::target, problem, state, parent, cut);
            test::check_assignment(test::target, problem, state);
            EXPECT_TRUE(std::holds_alternative<LocationRequirement>(
                state.slice(left).requirement));
            parent = right;
        }
        EXPECT_TRUE(std::holds_alternative<LocationRequirement>(
            state.slice(parent).requirement));
    }

    TEST(JitAllocationSplit, InteriorCutUsesSecondOccurrence)
    {
        const PackedProblem problem = pack_example();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &b = problem.bundles.front();
        EXPECT_EQ((Cut{1, 6}), find_cut(b, {0, 7, std::nullopt, std::nullopt}));
        EXPECT_EQ((Cut{2, 6}), find_cut(b, {1, 3, 6, 8}));
        EXPECT_EQ((Cut{3, 8}), find_cut(b, {2, 4, 6, 10}));
        EXPECT_EQ((Cut{5, std::nullopt}),
                  find_cut(b, {4, 7, 10, std::nullopt}));
    }

    TEST(JitAllocationSplit, EmptySliceNeedsAnInteriorBoundary)
    {
        const PackedProblem problem = pack_example();
        const Bundle &b = problem.bundles.front();
        EXPECT_EQ((Cut{1, 4}), find_cut(b, {1, 1, 2, 6}));
        EXPECT_FALSE(find_cut(b, {1, 1, 2, 4}));
    }

    TEST(JitAllocationSplit, DefinitionCanOnlySplitAtOrAfterNext)
    {
        const PackedProblem problem = pack_example();
        const Bundle &b = problem.bundles.front();
        EXPECT_EQ((Cut{1, 2}), find_cut(b, {0, 1, std::nullopt, 4}));
        EXPECT_FALSE(find_cut(b, {0, 1, std::nullopt, 2}));
        EXPECT_EQ((Cut{6, 14}), find_cut(b, {5, 6, std::nullopt, 18}));

        constexpr Frequency uniform[] = {{0, 1}};
        const LiveRangeScan scan{
            {{AllocationType::GPR64Raw,
              {{2, OccurrenceKind::Def,
                OccurrenceAnchor::temporary(InstructionId(0), 0),
                LocationRequirement::any_register()}}}},
            {}};
        const PackedProblem temp =
            finalize(test::target, scan, pack(scan), uniform);
        check_cuts(temp.bundles.front(), {0, 1, std::nullopt, std::nullopt},
                   {});
        EXPECT_FALSE(
            find_cut(temp.bundles.front(), {0, 1, std::nullopt, std::nullopt}));
    }

    TEST(JitAllocationSplit, PreferBeforeUseAndAllowReusingIncomingPoint)
    {
        const PackedProblem problem = pack_example();
        const Bundle &b = problem.bundles.front();
        EXPECT_EQ((Cut{3, 6}), find_cut(b, {2, 3, 6, 8}));
        EXPECT_EQ((Cut{3, 8}), find_cut(b, {3, 4, 6, 10}));
        // The Late use already has minimum coverage, but the continuation
        // can still receive the same value at the incoming point.
        EXPECT_EQ((Cut{4, 8}), find_cut(b, {3, 4, 8, 10}));
        EXPECT_FALSE(find_cut(b, {4, 5, 12, std::nullopt}));
    }
}  // namespace cl::jit::allocation
