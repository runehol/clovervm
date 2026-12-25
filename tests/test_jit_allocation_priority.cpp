#include "jit/allocation/priority.h"
#include "jit/allocation/split.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

namespace cl::jit::allocation
{
    namespace
    {
        using enum EvictionRank;
        using enum OccurrenceKind;
        using A = OccurrenceAnchor;
        constexpr Frequency uniform[] = {{0, 1}};

        EvictionPriority priority(const Bundle &bundle,
                                  const SliceBounds &bounds)
        {
            return eviction_priority(bundle, bounds,
                                     slice_coverage(bundle, bounds),
                                     find_cut(bundle, bounds).has_value());
        }

        PackedProblem pack_example()
        {
            const LiveRangeScan scan{
                {{AllocationType::GPR64,
                  {{1, Def, A::result(InstructionId(0)),
                    FixedLocation{PhysicalLocation::reg(test::gprs[0])}, true},
                   {7, Use, A::operand(InstructionId(1), 0), AnyRegister{},
                    true},
                   {10, Use, A::edge_argument(BlockEdgeId(0), 0), AnyRegister{},
                    true}}},
                 {AllocationType::GPR64,
                  {{15, Def, A::result(InstructionId(2)), AnyRegister{},
                    true}}}},
                {{{LiveRangeId(0), 2}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), uniform);
        }
    }  // namespace

    TEST(JitAllocationPriority, SplittableFixedAndEmptySlicesAreFlexible)
    {
        const PackedProblem problem = pack_example();
        ASSERT_EQ(1u, problem.bundles.size());
        const Bundle &bundle = problem.bundles.front();
        // Four marked occurrences in [1,11) and [15,16).
        EXPECT_EQ((EvictionPriority{Flexible, 4096 / 11}),
                  priority(bundle, {0, 4, std::nullopt, std::nullopt}));
        EXPECT_EQ((EvictionPriority{Flexible, 1024 / 3}),
                  priority(bundle, {0, 1, std::nullopt, 4}));
        EXPECT_EQ((EvictionPriority{UnsplittableFixed, 0}),
                  priority(bundle, {0, 1, std::nullopt, 2}));
        EXPECT_EQ((EvictionPriority{Flexible, 0}),
                  priority(bundle, {1, 1, 2, 4}));
        EXPECT_EQ((EvictionPriority{Flexible, 0}),
                  priority(bundle, {1, 1, 2, 6}));
    }

    TEST(JitAllocationPriority, LateUseCanSplitAtMinimumCoverage)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        // Both cover [6,8). Only the first can separate the continuation.
        EXPECT_EQ((EvictionPriority{Flexible, 512}),
                  priority(bundle, {1, 2, 6, 8}));
        EXPECT_EQ((EvictionPriority{UnsplittableFullInstruction, 0}),
                  priority(bundle, {1, 2, 6, std::nullopt}));
        EXPECT_EQ((EvictionPriority{UnsplittableHalfInstruction, 0}),
                  priority(bundle, {2, 3, 10, std::nullopt}));
        EXPECT_EQ((EvictionPriority{UnsplittableHalfInstruction, 0}),
                  priority(bundle, {3, 4, std::nullopt, std::nullopt}));
    }

    TEST(JitAllocationPriority, SingletonDefinitions)
    {
        const LiveRangeScan scan{
            {{AllocationType::GPR64,
              {{2, Def, A::temporary(InstructionId(0), 0), AnyRegister{},
                true}}},
             {AllocationType::GPR64,
              {{5, Def, A::result(InstructionId(1)), AnyLocation{}, true}}},
             {AllocationType::GPR64,
              {{7, Def, A::result(InstructionId(2)),
                FixedLocation{PhysicalLocation::stack(
                    {StackLocationKind::IncomingParameter, 0})},
                true}}}},
            {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), uniform);
        const SliceBounds whole{0, 1, std::nullopt, std::nullopt};
        EXPECT_EQ((EvictionPriority{UnsplittableFullInstruction, 0}),
                  priority(problem.bundle(BundleId(0)), whole));
        EXPECT_EQ((EvictionPriority{Flexible, 1024}),
                  priority(problem.bundle(BundleId(1)), whole));
        EXPECT_EQ((EvictionPriority{UnsplittableFixed, 0}),
                  priority(problem.bundle(BundleId(2)), whole));
    }

    TEST(JitAllocationPriority, ScaleBeforeDivisionAndSaturateAfterwards)
    {
        EXPECT_EQ(0u, eviction_weight(1, 1025));
        EXPECT_EQ(341u, eviction_weight(1, 3));
        constexpr RegisterBenefit large = uint64_t{1} << 60;
        EXPECT_EQ(large, eviction_weight(large, 1024));
        EXPECT_EQ(UINT64_MAX, eviction_weight(large, 1));
    }

    TEST(JitAllocationPriority, RankPrecedesWeight)
    {
        EXPECT_LT((EvictionPriority{Flexible, 1}),
                  (EvictionPriority{Flexible, 2}));
        EXPECT_LT((EvictionPriority{Flexible, UINT64_MAX}),
                  (EvictionPriority{UnsplittableHalfInstruction, 0}));
        EXPECT_LT((EvictionPriority{UnsplittableHalfInstruction, 0}),
                  (EvictionPriority{UnsplittableFullInstruction, 0}));
        EXPECT_LT((EvictionPriority{UnsplittableFullInstruction, 0}),
                  (EvictionPriority{UnsplittableFixed, 0}));
    }
}  // namespace cl::jit::allocation
