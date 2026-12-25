#include "jit/allocation/split.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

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
                {{AllocationType::GPR64,
                  {{1, Def, A::result(InstructionId(0)), AnyRegister{}, true},
                   {6, Use, A::operand(InstructionId(1), 0), AnyRegister{},
                    true},
                   {6, Use, A::operand(InstructionId(1), 1), AnyRegister{},
                    true},
                   {9, Use, A::operand(InstructionId(2), 0), AnyRegister{},
                    true},
                   {12, Use, A::operand(reuse, 0), AnyRegister{}, true}}},
                 {AllocationType::GPR64,
                  {{13, Def, A::result(reuse), AnyRegister{}, true},
                   {18, Use, A::operand(InstructionId(4), 0), AnyRegister{},
                    true}}}},
                {{{LiveRangeId(0), 4}, {LiveRangeId(1), 0}}}};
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

        void check_cuts(const Bundle &bundle, const SliceBounds &bounds,
                        const std::vector<Cut> &expected)
        {
            SCOPED_TRACE(::testing::Message() << "slice [" << bounds.begin_idx
                                              << ", " << bounds.end_idx << ")");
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
        const LiveRangeScan scan{
            {{AllocationType::GPR64,
              {{1, Def, A::result(InstructionId(0)), AnyRegister{}, true},
               {4, Use, A::operand(call, 0), AnyRegister{}, true},
               {4, Use, A::operand(call, 1), AnyRegister{}, true},
               {4, Use, A::operand(call, 2), AnyRegister{}, true}}}},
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
            {{AllocationType::GPR64,
              {{2, OccurrenceKind::Def,
                OccurrenceAnchor::temporary(InstructionId(0), 0), AnyRegister{},
                false}}}},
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
