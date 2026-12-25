#include "jit/allocation/coverage.h"
#include "jit/allocation/requirements.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        constexpr Frequency frequencies[] = {{0, 1},     {4, 10},     {6, 100},
                                             {10, 1000}, {14, 10000}, {24, 1}};

        PackedProblem pack_example()
        {
            using enum AllocationType;
            using enum OccurrenceKind;
            using A = OccurrenceAnchor;
            constexpr InstructionId a(0), b(1), c(2);
            // [1,9), [11,19), [19,26) include both a gap and a touching pair.
            const LiveRangeScan scan{
                {{GPR64Raw,
                  {{1, Def, A::result(a), LocationRequirement::any_location()},
                   {4, Use, A::operand(InstructionId(4), 0),
                    LocationRequirement::any_register()},
                   {8, Use, A::edge_argument(BlockEdgeId(0), 0),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{11, Def, A::result(b), LocationRequirement::any_location()},
                   {15, Use, A::operand(InstructionId(5), 0),
                    LocationRequirement::any_register()},
                   {18, Use, A::operand(c, 0),
                    LocationRequirement::any_register()}}},
                 {GPR64Raw,
                  {{19, Def, A::result(c), LocationRequirement::any_location()},
                   {25, Use, A::operand(InstructionId(6), 0),
                    LocationRequirement::any_register()}}}},
                {{{LiveRangeId(0), 2}, {LiveRangeId(1), 0}},
                 {{LiveRangeId(1), 2}, {LiveRangeId(2), 0}}}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }

        void check_coverage(const Bundle &bundle, const SliceBounds &bounds)
        {
            const auto expected = test::reference_coverage(bundle, bounds);
            const SliceCoverage view = slice_coverage(bundle, bounds);
            ASSERT_EQ(expected.size(),
                      view.last_interval - view.first_interval + 1);
            Position length = 0;
            for(IntervalIndex i = 0; i < expected.size(); ++i)
            {
                length += expected[i].stop - expected[i].start;
                EXPECT_EQ(expected[i],
                          view.interval(bundle, view.first_interval + i));
            }
            EXPECT_EQ(length, view.length(bundle));
        }

        void check_slice(const Bundle &bundle, const SliceBounds &bounds,
                         RegisterBenefit benefit,
                         const LocationRequirement &requirement)
        {
            check_coverage(bundle, bounds);
            EXPECT_EQ(benefit, register_benefit(bundle, bounds));
            const RequirementSummary summary =
                summarize(test::target, bundle, bounds);
            const auto *actual = std::get_if<LocationRequirement>(&summary);
            ASSERT_NE(nullptr, actual);
            ASSERT_EQ(requirement.kind(), actual->kind());
            if(const auto *fixed = requirement.fixed_location_if())
                EXPECT_TRUE(fixed->exactly_matches((*actual).fixed_location()));
        }
    }  // namespace

    TEST(JitSliceCoverage, RepeatedUsesShareOneIncomingPoint)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        const auto fixed = [](uint8_t n) {
            return LocationRequirement::fixed(
                PhysicalLocation::reg({test::gpr, n}));
        };
        constexpr InstructionId call(1);
        const LiveRangeScan scan{{{AllocationType::GPR64Raw,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::any_location()},
                                    {4, Use, A::operand(call, 0), fixed(0)},
                                    {4, Use, A::operand(call, 1), fixed(1)},
                                    {4, Use, A::operand(call, 2), fixed(2)}}}},
                                 {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundles.front();
        check_slice(bundle, {0, 1, std::nullopt, 4}, 0,
                    LocationRequirement::any_location());
        // All three receivers occupy [4,5), each with its own operand.
        check_slice(bundle, {1, 2, 4, std::nullopt}, 10, fixed(0));
        check_slice(bundle, {2, 3, 4, std::nullopt}, 10, fixed(1));
        check_slice(bundle, {3, 4, 4, std::nullopt}, 10, fixed(2));
    }

    TEST(JitSliceCoverage, ConsecutiveEmptySlicesShareOneOccurrenceIndex)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        const LiveRangeScan scan{{{AllocationType::GPR64Raw,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::any_register()},
                                    {8, Use, A::operand(InstructionId(1), 0),
                                     LocationRequirement::any_register()}}}},
                                 {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundles.front();
        check_slice(bundle, {0, 1, std::nullopt, 4}, 1,
                    LocationRequirement::any_register());
        check_slice(bundle, {1, 1, 4, 6}, 0,
                    LocationRequirement::any_location());
        check_slice(bundle, {1, 1, 6, 8}, 0,
                    LocationRequirement::any_location());
        check_slice(bundle, {1, 2, 8, std::nullopt}, 100,
                    LocationRequirement::any_register());
    }

    TEST(JitSliceCoverage, RegisterBenefitMatchesDirectScan)
    {
        const PackedProblem problem = pack_example();
        const Bundle &bundle = problem.bundles.front();
        ASSERT_EQ(bundle.occurrences.size() + 1, bundle.prefix_benefit.size());
        EXPECT_EQ(0u, bundle.prefix_benefit.front());
        for(OccurrenceIndex begin = 0; begin < bundle.occurrences.size();
            ++begin)
        {
            RegisterBenefit expected = 0;
            for(OccurrenceIndex end = begin; end < bundle.occurrences.size();
                ++end)
            {
                const Occurrence &o = bundle.occurrences[end];
                if(o.requirement.benefits_from_register())
                {
                    uint64_t frequency = 0;
                    for(const Frequency &f: frequencies)
                    {
                        if(f.start > o.position)
                            break;
                        frequency = f.frequency;
                    }
                    expected += frequency;
                }
                EXPECT_EQ(expected, register_benefit(bundle, {begin, end + 1,
                                                              std::nullopt,
                                                              std::nullopt}));
            }
        }
        EXPECT_EQ(0u, register_benefit(bundle, {4, 4, 12, 14}));
    }

    TEST(JitSliceCoverage, RegisterBenefitIsExactAbove32Bits)
    {
        using A = OccurrenceAnchor;
        LiveRange range{AllocationType::GPR64Raw,
                        {{1, OccurrenceKind::Def, A::result(InstructionId(0)),
                          LocationRequirement::any_register()}}};
        for(size_t i = 0; i < 4; ++i)
            range.occurrences.push_back({2, OccurrenceKind::Use,
                                         A::operand(InstructionId(1), i),
                                         LocationRequirement::any_register()});
        const LiveRangeScan scan{{range}, {}};
        constexpr Frequency hot[] = {{0, 1000000000}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), hot);
        const Bundle &bundle = problem.bundles.front();
        EXPECT_EQ(5000000000ULL,
                  register_benefit(bundle, {0, 5, std::nullopt, std::nullopt}));
        EXPECT_EQ(1000000000ULL,
                  register_benefit(bundle, {4, 5, 2, std::nullopt}));
    }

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
