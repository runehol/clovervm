#include "jit/allocation/packing.h"

#include <gtest/gtest.h>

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
}  // namespace cl::jit::allocation
