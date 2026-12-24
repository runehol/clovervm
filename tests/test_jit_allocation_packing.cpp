#include "jit/allocation/packing.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <utility>

namespace cl::jit::allocation
{
    TEST(JitAllocationPacking, EmptyScan)
    {
        const PackingState state = promote({});
        EXPECT_TRUE(state.ranges.empty());
        EXPECT_TRUE(state.bundles.empty());
    }

    TEST(JitAllocationPacking, SingletonIdsAndIntervalsFollowScanOrder)
    {
        using enum AllocationType;
        using enum OccurrenceKind;
        using Anchor = OccurrenceAnchor;
        constexpr InstructionId a(10), b(11), c(12), d(13);
        // Scan order differs from physical order. A and B deliberately overlap.
        const LiveRangeScan scan{
            {{GPR64,
              {{3, Def, Anchor::result(a), AnyLocation{}, false},
               {8, Use, Anchor::operand(c, 0), AnyRegister{}, true},
               {8, Use, Anchor::operand(c, 1), AnyRegister{}, true}}},
             {TaggedGPR64,
              {{0, Def, Anchor::result(b), AnyRegister{}, true},
               {9, Use, Anchor::operand(c, 2), AnyRegister{}, true}}},
             {GPR64, {{9, Def, Anchor::result(c), AnyRegister{}, true}}},
             {SIMD64,
              {{12, Def, Anchor::temporary(d, 0), AnyRegister{}, false}}}},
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
            ASSERT_EQ(BundleId(i), range.owner);
            const PackingBundle &bundle = state.bundle(range.owner);
            ASSERT_EQ(1u, bundle.ranges.size());
            EXPECT_EQ(id, bundle.ranges.front());
        }
    }

    namespace
    {
        // Assign IDs in insertion order so the physical sort cannot rely on
        // them.
        PackingBundle add_ranges(PackingState &state, BundleId owner,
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
        PackingBundle dst = add_ranges(state, BundleId(0), {{5, 7}, {9, 10}});
        const PackingBundle later = add_ranges(state, BundleId(1), {{10, 12}});
        const PackingBundle earlier =
            add_ranges(state, BundleId(2), {{0, 2}, {3, 5}});
        PackingBundle scratch;
        ASSERT_TRUE(try_merge_ranges(state, dst, later, scratch));
        ASSERT_TRUE(try_merge_ranges(state, dst, earlier, scratch));
        const PackingBundle expected{{LiveRangeId(3), LiveRangeId(4),
                                      LiveRangeId(0), LiveRangeId(1),
                                      LiveRangeId(2)}};
        EXPECT_EQ(expected.ranges, dst.ranges);
        EXPECT_TRUE(scratch.ranges.empty());
        EXPECT_EQ(BundleId(2), state.range(LiveRangeId(3)).owner);
    }

    TEST(JitAllocationPacking, InterleavedRangesAndInsertionIntoGap)
    {
        PackingState state;
        PackingBundle dst =
            add_ranges(state, BundleId(0), {{2, 5}, {8, 9}, {11, 12}});
        const PackingBundle src =
            add_ranges(state, BundleId(1), {{0, 2}, {6, 8}});
        const PackingBundle gap = add_ranges(state, BundleId(2), {{9, 11}});
        PackingBundle scratch;
        ASSERT_TRUE(try_merge_ranges(state, dst, src, scratch));
        ASSERT_TRUE(try_merge_ranges(state, dst, gap, scratch));
        const PackingBundle expected{{LiveRangeId(3), LiveRangeId(0),
                                      LiveRangeId(4), LiveRangeId(1),
                                      LiveRangeId(5), LiveRangeId(2)}};
        EXPECT_EQ(expected.ranges, dst.ranges);
        EXPECT_EQ(BundleId(1), state.range(LiveRangeId(4)).owner);
    }

    TEST(JitAllocationPacking, ConflictPreservesInputsAndScratchCanBeReused)
    {
        PackingState state;
        PackingBundle dst =
            add_ranges(state, BundleId(0), {{1, 3}, {6, 8}, {11, 14}});
        const PackingBundle original = dst;
        const PackingBundle immediate =
            add_ranges(state, BundleId(1), {{1, 2}});
        const PackingBundle late_conflict =
            add_ranges(state, BundleId(2), {{3, 5}, {10, 12}});
        const PackingBundle compatible =
            add_ranges(state, BundleId(3), {{3, 5}, {8, 10}, {14, 15}});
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
                AllocationType::GPR64,
                {{start, OccurrenceKind::Def,
                  OccurrenceAnchor::result(InstructionId(id.value())),
                  AnyLocation{}, false},
                 {exit, OccurrenceKind::Use,
                  OccurrenceAnchor::edge_argument(BlockEdgeId(id.value()), 0),
                  AnyLocation{}, false}}};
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
        EXPECT_EQ(expected.ranges, state.bundle(BundleId(1)).ranges);
        EXPECT_TRUE(state.bundle(BundleId(0)).ranges.empty());
        EXPECT_TRUE(state.bundle(BundleId(2)).ranges.empty());
        EXPECT_TRUE(state.bundle(BundleId(3)).ranges.empty());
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
        EXPECT_EQ(expected.ranges, state.bundle(BundleId(0)).ranges);
        EXPECT_EQ(BundleId(0), state.range(c).owner);
        EXPECT_EQ(BundleId(0), state.range(d).owner);
    }

    TEST(JitAllocationPacking, FirstCompatibleRequestWins)
    {
        // A and B overlap. Either can join C, but they cannot both join it.
        LiveRangeScan scan{{edge_range(a, 1, 4),
                            edge_range(b, 3, 4),
                            {AllocationType::GPR64,
                             {{7, OccurrenceKind::Def,
                               OccurrenceAnchor::result(InstructionId(2)),
                               AnyLocation{}, false},
                              {8, OccurrenceKind::Use,
                               OccurrenceAnchor::operand(InstructionId(3), 0),
                               AnyRegister{}, true}}},
                            {AllocationType::GPR64,
                             {{9, OccurrenceKind::Def,
                               OccurrenceAnchor::result(InstructionId(3)),
                               AnyRegister{}, true}}}},
                           {edge(a, c), edge(b, c), {{c, 1}, {d, 0}}}};
        for(int order = 0; order < 2; ++order)
        {
            const LiveRangeId winner = order == 0 ? a : b;
            const LiveRangeId loser = order == 0 ? b : a;
            const PackingState state = pack(scan);
            check_partition(state);
            const PackingBundle expected{{winner, c, d}};
            EXPECT_EQ(expected.ranges,
                      state.bundle(BundleId(winner.value())).ranges);
            EXPECT_EQ(BundleId(loser.value()), state.range(loser).owner);
            std::swap(scan.connections[0], scan.connections[1]);
        }
    }
}  // namespace cl::jit::allocation
