#include "jit/allocation/coverage.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        PackedProblem pack_example()
        {
            using enum AllocationType;
            using enum OccurrenceKind;
            using A = OccurrenceAnchor;
            constexpr InstructionId a(0), b(1), c(2);
            // [1,9), [11,19), [19,26) include both a gap and a touching pair.
            const LiveRangeScan scan{
                {{GPR64,
                  {{1, Def, A::result(a), AnyLocation{}, false},
                   {4, Use, A::operand(InstructionId(4), 0), AnyRegister{},
                    true},
                   {8, Use, A::edge_argument(BlockEdgeId(0), 0), AnyLocation{},
                    false}}},
                 {GPR64,
                  {{11, Def, A::result(b), AnyLocation{}, false},
                   {15, Use, A::operand(InstructionId(5), 0), AnyRegister{},
                    true},
                   {18, Use, A::operand(c, 0), AnyRegister{}, true}}},
                 {GPR64,
                  {{19, Def, A::result(c), AnyLocation{}, false},
                   {25, Use, A::operand(InstructionId(6), 0), AnyRegister{},
                    true}}}},
                {{{LiveRangeId(0), 2}, {LiveRangeId(1), 0}},
                 {{LiveRangeId(1), 2}, {LiveRangeId(2), 0}}}};
            return finalize(scan, pack(scan));
        }

        // Reconstruct each run directly, independently of the bundle tables.
        void check_coverage(const Bundle &bundle, const SliceBounds &bounds)
        {
            const auto &[begin, end, incoming, outgoing] = bounds;
            std::vector<Interval> expected;
            if(incoming)
                expected.push_back({*incoming, *incoming});
            for(size_t i = begin; i < end; ++i)
            {
                const Occurrence &o = bundle.occurrences[i];
                if(o.kind == OccurrenceKind::Def)
                    expected.push_back(o.minimum_coverage());
                else
                    expected.back().stop = o.minimum_coverage().stop;
            }
            if(outgoing)
                expected.back().stop =
                    std::max(expected.back().stop, *outgoing);

            const SliceCoverage view = slice_coverage(bundle, bounds);
            ASSERT_EQ(expected.size(),
                      view.last_interval - view.first_interval + 1);
            Position length = 0;
            for(size_t i = 0; i < expected.size(); ++i)
            {
                length += expected[i].stop - expected[i].start;
                EXPECT_EQ(expected[i],
                          view.interval(bundle, view.first_interval + i));
            }
            EXPECT_EQ(length, view.length(bundle));
        }
    }  // namespace

    TEST(JitSliceCoverage, ClipsOuterIntervalsAndPreservesGaps)
    {
        const PackedProblem problem = pack_example();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &bundle = problem.bundles.front();
        check_coverage(bundle, {0, 8, std::nullopt, std::nullopt});
        check_coverage(bundle, {1, 7, 2, 22});
        check_coverage(bundle, {4, 7, 12, 22});
        check_coverage(bundle, {3, 4, std::nullopt, 14});
        check_coverage(bundle, {7, 8, 22, std::nullopt});
    }

    TEST(JitSliceCoverage, RetainedUseExtendsPastOutgoingPoint)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        check_coverage(bundle, {0, 2, std::nullopt, 4});
        check_coverage(bundle, {4, 5, 12, 14});
    }

    TEST(JitSliceCoverage, EmptySlicesUseFollowingOccurrenceInterval)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        check_coverage(bundle, {4, 4, 12, 14});
        check_coverage(bundle, {7, 7, 20, 24});
        EXPECT_EQ(1u, slice_coverage(bundle, {4, 4, 12, 14}).first_interval);
        EXPECT_EQ(2u, slice_coverage(bundle, {7, 7, 20, 24}).first_interval);
    }
}  // namespace cl::jit::allocation
