#include "jit/allocation/coverage.h"
#include "jit/allocation/requirements.h"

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
            return finalize(test::target, scan, pack(scan), frequencies);
        }

        // Reconstruct each run directly, independently of the bundle tables.
        void check_coverage(const Bundle &bundle, const SliceBounds &bounds)
        {
            const auto &[begin, end, incoming, outgoing] = bounds;
            std::vector<Interval> expected;
            if(incoming)
                expected.push_back({*incoming, *incoming});
            for(OccurrenceIndex i = begin; i < end; ++i)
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
            ASSERT_EQ(requirement.index(), actual->index());
            if(const auto *fixed = std::get_if<FixedLocation>(&requirement))
                EXPECT_TRUE(fixed->location.exactly_matches(
                    std::get<FixedLocation>(*actual).location));
        }
    }  // namespace

    TEST(JitSliceCoverage, RepeatedUsesShareOneIncomingPoint)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        const auto fixed = [](uint8_t n) {
            return FixedLocation{PhysicalLocation::reg({test::gpr, n})};
        };
        constexpr InstructionId call(1);
        const LiveRangeScan scan{
            {{AllocationType::GPR64,
              {{1, Def, A::result(InstructionId(0)), AnyLocation{}, false},
               {4, Use, A::operand(call, 0), fixed(0), true},
               {4, Use, A::operand(call, 1), fixed(1), false},
               {4, Use, A::operand(call, 2), fixed(2), true}}}},
            {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundles.front();
        check_slice(bundle, {0, 1, std::nullopt, 4}, 0, AnyLocation{});
        // All three receivers occupy [4,5), each with its own operand.
        check_slice(bundle, {1, 2, 4, std::nullopt}, 10, fixed(0));
        check_slice(bundle, {2, 3, 4, std::nullopt}, 0, fixed(1));
        check_slice(bundle, {3, 4, 4, std::nullopt}, 10, fixed(2));
    }

    TEST(JitSliceCoverage, ConsecutiveEmptySlicesShareOneOccurrenceIndex)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        const LiveRangeScan scan{
            {{AllocationType::GPR64,
              {{1, Def, A::result(InstructionId(0)), AnyRegister{}, true},
               {8, Use, A::operand(InstructionId(1), 0), AnyRegister{},
                true}}}},
            {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const Bundle &bundle = problem.bundles.front();
        check_slice(bundle, {0, 1, std::nullopt, 4}, 1, AnyRegister{});
        check_slice(bundle, {1, 1, 4, 6}, 0, AnyLocation{});
        check_slice(bundle, {1, 1, 6, 8}, 0, AnyLocation{});
        check_slice(bundle, {1, 2, 8, std::nullopt}, 100, AnyRegister{});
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
                if(o.benefits_from_register)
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
        LiveRange range{AllocationType::GPR64,
                        {{1, OccurrenceKind::Def, A::result(InstructionId(0)),
                          AnyRegister{}, true}}};
        for(size_t i = 0; i < 4; ++i)
            range.occurrences.push_back({2, OccurrenceKind::Use,
                                         A::operand(InstructionId(1), i),
                                         AnyRegister{}, true});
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
