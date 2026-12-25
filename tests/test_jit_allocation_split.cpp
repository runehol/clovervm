#include "jit/allocation/split.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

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
    }  // namespace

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
