#include "jit/allocation/packing.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <utility>

namespace cl::jit::allocation
{
    namespace
    {
        constexpr Frequency uniform[] = {{0, 1}};
    }

    TEST(JitAllocationPacking, EmptyScan)
    {
        const PackingState state = promote({});
        EXPECT_TRUE(state.ranges.empty());
        EXPECT_TRUE(state.bundles.empty());
        const PackedProblem result = finalize(test::target, {}, state, uniform);
        EXPECT_TRUE(result.bundles.empty());
    }

    TEST(JitAllocationPacking, SingletonIdsAndIntervalsFollowScanOrder)
    {
        using enum AllocationType;
        using enum OccurrenceKind;
        using Anchor = OccurrenceAnchor;
        constexpr InstructionId a(10), b(11), c(12), d(13);
        // Scan order differs from physical order. A and B deliberately overlap.
        const LiveRangeScan scan{
            {{GPR64Raw,
              {{3, Def, Anchor::result(a), LocationRequirement::any_location(),
                false},
               {8, Use, Anchor::operand(c, 0),
                LocationRequirement::any_register(), true},
               {8, Use, Anchor::operand(c, 1),
                LocationRequirement::any_register(), true}}},
             {GPR64Tagged,
              {{0, Def, Anchor::result(b), LocationRequirement::any_register(),
                true},
               {9, Use, Anchor::operand(c, 2),
                LocationRequirement::any_register(), true}}},
             {GPR64Raw,
              {{9, Def, Anchor::result(c), LocationRequirement::any_register(),
                true}}},
             {SIMD64,
              {{12, Def, Anchor::temporary(d, 0),
                LocationRequirement::any_register(), false}}}},
            {{{LiveRangeId(0), 1}, {LiveRangeId(2), 0}}}};

        const PackingState state = promote(scan);
        const std::vector<Interval> expected{
            {3, 9}, {0, 10}, {9, 10}, {12, 14}};
        ASSERT_EQ(expected.size(), state.ranges.size());
        ASSERT_EQ(expected.size(), state.bundles.size());
        for(uint32_t i = 0; i < expected.size(); ++i)
        {
            const LiveRangeId id(i);
            const PackingRange &range = state.range(id);
            EXPECT_EQ(expected[i], range.interval);
            ASSERT_EQ(PackingBundleId(i), range.owner);
            const PackingBundle &bundle = state.bundle(range.owner);
            ASSERT_EQ(1u, bundle.ranges.size());
            EXPECT_EQ(id, bundle.ranges.front());
        }
    }

    namespace
    {
        // Assign IDs in insertion order so the physical sort cannot rely on
        // them.
        PackingBundle add_ranges(PackingState &state, PackingBundleId owner,
                                 std::initializer_list<Interval> intervals)
        {
            PackingBundle bundle;
            for(Interval interval: intervals)
            {
                bundle.ranges.emplace_back(
                    static_cast<uint32_t>(state.ranges.size()));
                state.ranges.push_back({interval, owner});
            }
            return bundle;
        }
    }  // namespace

    TEST(JitAllocationPacking, AppendAndPrependTouchingRanges)
    {
        PackingState state;
        PackingBundle dst =
            add_ranges(state, PackingBundleId(0), {{5, 7}, {9, 10}});
        const PackingBundle later =
            add_ranges(state, PackingBundleId(1), {{10, 12}});
        const PackingBundle earlier =
            add_ranges(state, PackingBundleId(2), {{0, 2}, {3, 5}});
        PackingBundle scratch;
        ASSERT_TRUE(try_merge_ranges(state, dst, later, scratch));
        ASSERT_TRUE(try_merge_ranges(state, dst, earlier, scratch));
        const PackingBundle expected{{LiveRangeId(3), LiveRangeId(4),
                                      LiveRangeId(0), LiveRangeId(1),
                                      LiveRangeId(2)}};
        EXPECT_EQ(expected.ranges, dst.ranges);
        EXPECT_TRUE(scratch.ranges.empty());
        EXPECT_EQ(PackingBundleId(2), state.range(LiveRangeId(3)).owner);
    }

    TEST(JitAllocationPacking, InterleavedRangesAndInsertionIntoGap)
    {
        PackingState state;
        PackingBundle dst =
            add_ranges(state, PackingBundleId(0), {{2, 5}, {8, 9}, {11, 12}});
        const PackingBundle src =
            add_ranges(state, PackingBundleId(1), {{0, 2}, {6, 8}});
        const PackingBundle gap =
            add_ranges(state, PackingBundleId(2), {{9, 11}});
        PackingBundle scratch;
        ASSERT_TRUE(try_merge_ranges(state, dst, src, scratch));
        ASSERT_TRUE(try_merge_ranges(state, dst, gap, scratch));
        const PackingBundle expected{{LiveRangeId(3), LiveRangeId(0),
                                      LiveRangeId(4), LiveRangeId(1),
                                      LiveRangeId(5), LiveRangeId(2)}};
        EXPECT_EQ(expected.ranges, dst.ranges);
        EXPECT_EQ(PackingBundleId(1), state.range(LiveRangeId(4)).owner);
    }

    TEST(JitAllocationPacking, ConflictPreservesInputsAndScratchCanBeReused)
    {
        PackingState state;
        PackingBundle dst =
            add_ranges(state, PackingBundleId(0), {{1, 3}, {6, 8}, {11, 14}});
        const PackingBundle original = dst;
        const PackingBundle immediate =
            add_ranges(state, PackingBundleId(1), {{1, 2}});
        const PackingBundle late_conflict =
            add_ranges(state, PackingBundleId(2), {{3, 5}, {10, 12}});
        const PackingBundle compatible =
            add_ranges(state, PackingBundleId(3), {{3, 5}, {8, 10}, {14, 15}});
        PackingBundle scratch;
        for(const PackingBundle &src: {immediate, late_conflict})
        {
            const PackingBundle saved = src;
            EXPECT_FALSE(try_merge_ranges(state, dst, src, scratch));
            EXPECT_EQ(original.ranges, dst.ranges);
            EXPECT_EQ(saved.ranges, src.ranges);
        }
        ASSERT_TRUE(try_merge_ranges(state, dst, compatible, scratch));
        const PackingBundle expected{{LiveRangeId(0), LiveRangeId(6),
                                      LiveRangeId(1), LiveRangeId(7),
                                      LiveRangeId(2), LiveRangeId(8)}};
        EXPECT_EQ(expected.ranges, dst.ranges);
    }

    namespace
    {
        constexpr LiveRangeId a(0), b(1), c(2), d(3);

        LiveRange edge_range(LiveRangeId id, Position start, Position exit)
        {
            return {
                AllocationType::GPR64Raw,
                {{start, OccurrenceKind::Def,
                  OccurrenceAnchor::result(InstructionId(id.value())),
                  LocationRequirement::any_location(), false},
                 {exit, OccurrenceKind::Use,
                  OccurrenceAnchor::edge_argument(BlockEdgeId(id.value()), 0),
                  LocationRequirement::any_location(), false}}};
        }

        Connection edge(LiveRangeId from, LiveRangeId to)
        {
            return {{from, 1}, {to, 0}};
        }

        void check_partition(const PackingState &state)
        {
            std::vector<size_t> visits(state.ranges.size());
            for(size_t i = 0; i < state.bundles.size(); ++i)
            {
                Position previous_stop = 0;
                for(LiveRangeId id: state.bundles[i].ranges)
                {
                    ASSERT_LT(id.value(), state.ranges.size());
                    ++visits[id.value()];
                    const PackingRange &range = state.range(id);
                    EXPECT_EQ(i, range.owner.value());
                    EXPECT_LE(previous_stop, range.interval.start);
                    previous_stop = range.interval.stop;
                }
            }
            for(size_t count: visits)
                EXPECT_EQ(1u, count);
        }

        void check_connections(const LiveRangeScan &scan,
                               const PackedProblem &packed)
        {
            size_t entries = 0;
            for(const Bundle &bundle: packed.bundles)
            {
                entries += bundle.connections.size();
                for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
                {
                    const auto row = bundle.incident(i, i + 1);
                    const auto here = bundle.occurrences[i].anchor;
                    size_t k = 0;
                    for(const auto &[src, dst, frequency]: scan.connections)
                    {
                        const auto from = scan.occurrence(src).anchor;
                        const auto to = scan.occurrence(dst).anchor;
                        if(here != from && here != to)
                            continue;
                        ASSERT_LT(k, row.size());
                        EXPECT_EQ(here == from ? to : from,
                                  packed.occurrence(row[k].other).anchor);
                        EXPECT_EQ(frequency, row[k].frequency);
                        ++k;
                    }
                    EXPECT_EQ(k, row.size());
                }
            }
            EXPECT_EQ(2 * scan.connections.size(), entries);
        }
    }  // namespace

    TEST(JitAllocationPacking, LargerOwnerSurvivesPrependAppendAndBackedge)
    {
        // Merge B and C, prepend A, then reach B's bundle through C.
        // The backedge now connects two ranges with the same owner.
        const LiveRangeScan scan{
            {edge_range(a, 1, 2), edge_range(b, 5, 6), edge_range(c, 9, 10),
             edge_range(d, 13, 14)},
            {edge(b, c), edge(a, b), edge(c, d), edge(d, a)}};
        const PackingState state = pack(scan);
        check_partition(state);
        const PackingBundle expected{{a, b, c, d}};
        EXPECT_EQ(expected.ranges, state.bundle(PackingBundleId(1)).ranges);
        EXPECT_TRUE(state.bundle(PackingBundleId(0)).ranges.empty());
        EXPECT_TRUE(state.bundle(PackingBundleId(2)).ranges.empty());
        EXPECT_TRUE(state.bundle(PackingBundleId(3)).ranges.empty());
        const PackedProblem packed =
            finalize(test::target, scan, state, uniform);
        ASSERT_EQ(1u, packed.bundles.size());
        check_connections(scan, packed);
    }

    TEST(JitAllocationPacking, MergingThroughRetiredIdsUpdatesEveryOwner)
    {
        // The first two requests retire B and D. The third joins their
        // current bundles, whose ranges interleave in physical order.
        const LiveRangeScan scan{{edge_range(a, 1, 2), edge_range(b, 9, 10),
                                  edge_range(c, 5, 6), edge_range(d, 13, 14)},
                                 {edge(a, b), edge(c, d), edge(b, d)}};
        const PackingState state = pack(scan);
        check_partition(state);
        const PackingBundle expected{{a, c, b, d}};
        EXPECT_EQ(expected.ranges, state.bundle(PackingBundleId(0)).ranges);
        EXPECT_EQ(PackingBundleId(0), state.range(c).owner);
        EXPECT_EQ(PackingBundleId(0), state.range(d).owner);
        const PackedProblem packed =
            finalize(test::target, scan, state, uniform);
        check_connections(scan, packed);
        const auto &os = packed.bundle(BundleId(0)).occurrences;
        const std::vector<Interval> intervals{
            {1, 3}, {5, 7}, {9, 11}, {13, 15}};
        EXPECT_EQ(intervals, packed.bundle(BundleId(0)).coverage);
        EXPECT_EQ((std::vector<Position>{0, 2, 4, 6}),
                  packed.bundle(BundleId(0)).gaps);
        EXPECT_EQ((std::vector<IntervalIndex>{0, 0, 1, 1, 2, 2, 3, 3}),
                  packed.bundle(BundleId(0)).interval_by_occurrence);
        ASSERT_EQ(8u, os.size());
        OccurrenceIndex index = 0;
        for(LiveRangeId id: {a, c, b, d})
            for(const Occurrence &o: scan.range(id).occurrences)
                EXPECT_EQ(o.anchor, os[index++].anchor);
    }

    TEST(JitAllocationPacking, HotterConnectionWinsAndTiesKeepScanOrder)
    {
        // A and B overlap, so only one can join C. D can join either way.
        LiveRangeScan scan{{edge_range(a, 1, 4), edge_range(b, 3, 6),
                            edge_range(c, 9, 10), edge_range(d, 13, 14)},
                           {edge(a, c), edge(b, c), edge(c, d)}};
        scan.connections[1].frequency = 100;
        scan.connections[2].frequency = 100;
        order_connections_for_packing(scan);
        EXPECT_EQ(b, scan.connections[0].source.range);
        EXPECT_EQ(c, scan.connections[1].source.range);
        EXPECT_EQ(a, scan.connections[2].source.range);
        const PackingState state = pack(scan);
        EXPECT_NE(state.range(a).owner, state.range(c).owner);
        EXPECT_EQ(state.range(b).owner, state.range(c).owner);
        EXPECT_EQ(state.range(c).owner, state.range(d).owner);
        check_connections(scan, finalize(test::target, scan, state, uniform));
    }

    TEST(JitAllocationPacking, FirstCompatibleRequestWins)
    {
        // A and B overlap. Either can join C, but they cannot both join it.
        LiveRangeScan scan{{edge_range(a, 1, 4),
                            edge_range(b, 3, 4),
                            {AllocationType::GPR64Raw,
                             {{7, OccurrenceKind::Def,
                               OccurrenceAnchor::result(InstructionId(2)),
                               LocationRequirement::any_location(), false},
                              {8, OccurrenceKind::Use,
                               OccurrenceAnchor::operand(InstructionId(3), 0),
                               LocationRequirement::any_register(), true}}},
                            {AllocationType::GPR64Raw,
                             {{9, OccurrenceKind::Def,
                               OccurrenceAnchor::result(InstructionId(3)),
                               LocationRequirement::any_register(), true}}}},
                           {edge(a, c), edge(b, c), {{c, 1}, {d, 0}}}};
        for(int order = 0; order < 2; ++order)
        {
            const LiveRangeId winner = order == 0 ? a : b;
            const LiveRangeId loser = order == 0 ? b : a;
            const PackingState state = pack(scan);
            check_partition(state);
            const PackingBundle expected{{winner, c, d}};
            EXPECT_EQ(expected.ranges,
                      state.bundle(PackingBundleId(winner.value())).ranges);
            EXPECT_EQ(PackingBundleId(loser.value()), state.range(loser).owner);
            const PackedProblem packed =
                finalize(test::target, scan, state, uniform);
            ASSERT_EQ(2u, packed.bundles.size());
            check_connections(scan, packed);
            // The parameter receives both edges, one internal and one external.
            const auto &merged = packed.bundle(BundleId(winner.value()));
            const auto edges = merged.incident(2, 3);
            ASSERT_EQ(2u, edges.size());
            EXPECT_EQ(winner.value(), edges[0].other.bundle.value());
            EXPECT_EQ(loser.value(), edges[1].other.bundle.value());
            EXPECT_EQ(4u, merged.incident(1, 4).size());
            EXPECT_TRUE(merged.incident(2, 2).empty());
            EXPECT_TRUE(merged.incident(5, 5).empty());
            std::swap(scan.connections[0], scan.connections[1]);
        }
    }

    TEST(JitAllocationPacking,
         CompactIdsAndPreserveEqualPositionOperandsAfterScanDies)
    {
        const PackedProblem packed = [] {
            using enum AllocationType;
            using enum OccurrenceKind;
            using Anchor = OccurrenceAnchor;
            // B absorbs A, leaving slot zero empty. C stays independent.
            const LiveRangeScan scan{
                {{GPR64Tagged,
                  {{5, Def, Anchor::result(InstructionId(0)),
                    LocationRequirement::any_location(), false},
                   {6, Use, Anchor::operand(InstructionId(3), 1),
                    LocationRequirement::any_register(), true},
                   {6, Use, Anchor::operand(InstructionId(3), 0),
                    LocationRequirement::any_register(), true}}},
                 {GPR64Tagged,
                  {{1, Def, Anchor::result(InstructionId(1)),
                    LocationRequirement::any_location(), false},
                   {2, Use, Anchor::edge_argument(BlockEdgeId(1), 0),
                    LocationRequirement::any_location(), false}}},
                 {SIMD64,
                  {{3, Def, Anchor::result(InstructionId(2)),
                    LocationRequirement::any_register(), true}}},
                 {GPR64Tagged,
                  {{7, Def, Anchor::result(InstructionId(3)),
                    LocationRequirement::any_register(), true}}}},
                {edge(b, a), {{a, 1}, {d, 0}}}};
            return finalize(test::target, scan, pack(scan), uniform);
        }();

        ASSERT_EQ(2u, packed.bundles.size());
        const Bundle &first = packed.bundle(BundleId(0));
        EXPECT_EQ(AllocationType::GPR64Tagged, first.type);
        EXPECT_EQ(AllocationType::SIMD64, packed.bundle(BundleId(1)).type);
        EXPECT_EQ((std::vector<Interval>{{3, 4}}),
                  packed.bundle(BundleId(1)).coverage);
        EXPECT_EQ((std::vector<Position>{0}), packed.bundle(BundleId(1)).gaps);
        EXPECT_EQ((std::vector<IntervalIndex>{0}),
                  packed.bundle(BundleId(1)).interval_by_occurrence);
        EXPECT_EQ((std::vector<Interval>{{1, 3}, {5, 7}, {7, 8}}),
                  first.coverage);
        EXPECT_EQ((std::vector<Position>{0, 2, 2}), first.gaps);
        EXPECT_EQ((std::vector<IntervalIndex>{0, 0, 1, 1, 1, 2}),
                  first.interval_by_occurrence);
        ASSERT_EQ(6u, first.occurrences.size());
        const auto reuse = first.incident(3, 4);
        ASSERT_EQ(1u, reuse.size());
        EXPECT_EQ((BundleOccurrence{BundleId(0), 5}), reuse.front().other);
        const auto reverse = first.incident(5, 6);
        ASSERT_EQ(1u, reverse.size());
        EXPECT_EQ((BundleOccurrence{BundleId(0), 3}), reverse.front().other);
        EXPECT_TRUE(first.incident(4, 5).empty());
        EXPECT_TRUE(packed.bundle(BundleId(1)).incident(0, 1).empty());
        EXPECT_EQ(OccurrenceAnchor::operand(InstructionId(3), 1),
                  packed.occurrence(reverse.front().other).anchor);
        EXPECT_EQ(OccurrenceAnchor::operand(InstructionId(3), 0),
                  first.occurrences[4].anchor);
        EXPECT_EQ(OccurrenceAnchor::result(InstructionId(3)),
                  packed.occurrence(reuse.front().other).anchor);
    }
}  // namespace cl::jit::allocation
