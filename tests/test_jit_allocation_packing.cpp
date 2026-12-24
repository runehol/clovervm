#include "jit/allocation/packing.h"

#include <gtest/gtest.h>

namespace cl::jit::allocation
{
    TEST(JitAllocationPacking, EmptyScan)
    {
        const PackingState state = promote({});
        EXPECT_TRUE(state.intervals.empty());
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
            {SameAsInput{c, 0}}};

        const PackingState state = promote(scan);
        ASSERT_EQ(scan.live_ranges.size(), state.bundles.size());
        for(size_t i = 0; i < state.bundles.size(); ++i)
        {
            const PackingBundle &bundle = state.bundles[i];
            ASSERT_EQ(1u, bundle.ranges.size());
            EXPECT_EQ(i, bundle.ranges.front().value());
        }
        const std::vector<Interval> expected{
            {3, 9}, {0, 10}, {9, 10}, {12, 14}};
        EXPECT_EQ(expected, state.intervals);
    }
}  // namespace cl::jit::allocation
