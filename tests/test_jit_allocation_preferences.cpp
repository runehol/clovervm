#include "jit/allocation/preferences.h"
#include "jit/allocation/split.h"

#include "allocation_differential/placement.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>

namespace cl::jit::allocation
{
    namespace
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        using differential::SpillRequest;
        using differential::try_place;
        constexpr Frequency frequencies[] = {{0, 1}, {2, 10}, {4, 100}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);

        void expect_benefit(const PlacementPreferences &preferences,
                            PhysicalLocation location, uint64_t expected)
        {
            const auto it = std::ranges::find(preferences, location,
                                              &PlacementPreference::location);
            ASSERT_NE(preferences.end(), it);
            EXPECT_EQ(expected, it->benefit);
        }

        PackedProblem repeated_uses()
        {
            const LiveRangeScan scan{
                {{GPR64Raw,
                  {{1, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_location(), false},
                   {6, Use, A::operand(InstructionId(1), 0),
                    LocationRequirement::any_location(), false},
                   {6, Use, A::operand(InstructionId(1), 1),
                    LocationRequirement::any_location(), false}}}},
                {}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }
    }  // namespace

    TEST(JitAllocationPreferences,
         ReceiversShareTheSourceAndNeverPreferEachOther)
    {
        const auto problem = repeated_uses();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const BundleId bundle(0);
        const auto [source, uses] =
            split(test::target, problem, state, state.owning_slice({bundle, 0}),
                  {1, 6});
        const auto [first, last] =
            split(test::target, problem, state, uses, {2, 6});
        PlacementPreferences preferences;
        ASSERT_TRUE(
            try_place(test::target, problem, state, bundle, 1, x1.reg()));
        collect_preferences(problem, state, last, frequencies, preferences);
        EXPECT_TRUE(preferences.empty());

        AllocationState receivers = state;
        ASSERT_TRUE(
            try_place(test::target, problem, receivers, bundle, 2, x0.reg()));
        collect_preferences(problem, receivers, source, frequencies,
                            preferences);
        ASSERT_EQ(2u, preferences.size());
        expect_benefit(preferences, x0, 100);
        expect_benefit(preferences, x1, 100);

        ASSERT_TRUE(
            try_place(test::target, problem, state, bundle, 0, x0.reg()));
        collect_preferences(problem, state, last, frequencies, preferences);
        ASSERT_EQ(1u, preferences.size());
        expect_benefit(preferences, x0, 100);
        EXPECT_EQ(x1, state.slice_assignment(first));
    }

    TEST(JitAllocationPreferences, EmptySliceCombinesBothTransfersToOneSlot)
    {
        const auto problem = repeated_uses();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const BundleId bundle(0);
        const auto first = split(test::target, problem, state,
                                 state.owning_slice({bundle, 0}), {1, 2});
        const auto second =
            split(test::target, problem, state, first.right, {1, 4});
        const SpillRequest slot{8, 0};
        ASSERT_TRUE(try_place(test::target, problem, state, bundle, 0, slot));
        ASSERT_TRUE(try_place(test::target, problem, state, bundle, 2, slot));
        PlacementPreferences preferences;
        collect_preferences(problem, state, second.left, frequencies,
                            preferences);
        ASSERT_EQ(1u, preferences.size());
        expect_benefit(preferences, state.spill_region.slot(GPR64Raw, 0), 110);
    }

    TEST(JitAllocationPreferences, ReusedInputOnlyCountsAfterSeparation)
    {
        const InstructionId reuse(1);
        const LiveRangeScan scan{
            {{GPR64Raw,
              {{1, Def, A::result(InstructionId(0)),
                LocationRequirement::any_location(), false},
               {6, Use, A::operand(reuse, 0),
                LocationRequirement::any_register(), true}}},
             {GPR64Raw,
              {{7, Def, A::result(reuse), LocationRequirement::any_register(),
                true}}}},
            {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}, 100}}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        ASSERT_EQ(1u, problem.bundles.size());
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const BundleId bundle(0);
        const SliceId parent = state.owning_slice({bundle, 0});
        PlacementPreferences preferences;
        collect_preferences(problem, state, parent, frequencies, preferences);
        EXPECT_TRUE(preferences.empty());
        const auto [input, result] =
            split(test::target, problem, state, parent, {2, std::nullopt});
        ASSERT_TRUE(
            try_place(test::target, problem, state, bundle, 1, x1.reg()));
        EXPECT_EQ(x1, state.slice_assignment(result));
        collect_preferences(problem, state, input, frequencies, preferences);
        ASSERT_EQ(1u, preferences.size());
        expect_benefit(preferences, x1, 100);
    }

    TEST(JitAllocationPreferences, EdgeBenefitsFollowEvictionAndReassignment)
    {
        // Keep the parameter separate so each edge can influence placement.
        LiveRangeScan scan;
        for(uint32_t i = 0; i < 6; ++i)
        {
            scan.live_ranges.push_back(
                {GPR64Raw,
                 {{1, Def, A::result(InstructionId(i)),
                   LocationRequirement::any_location(), false},
                  {4, Use, A::edge_argument(BlockEdgeId(i), 0),
                   LocationRequirement::any_location(), false}}});
            scan.connections.push_back(
                {{LiveRangeId(i), 1}, {LiveRangeId(6), 0}, i + 1});
        }
        scan.live_ranges.push_back(
            {GPR64Raw,
             {{7, Def, A::result(InstructionId(6)),
               LocationRequirement::any_location(), false}}});
        scan.live_ranges.push_back({GPR64Raw,
                                    {{3, Def, A::result(InstructionId(7)),
                                      LocationRequirement::fixed(x0), false}}});
        ASSERT_TRUE(well_formed(test::target, scan));
        const auto problem =
            finalize(test::target, scan, promote(scan), frequencies);
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const SliceId parameter = state.owning_slice({BundleId(6), 0});
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        for(uint32_t i = 1; i < 6; ++i)
            ASSERT_TRUE(try_place(test::target, problem, state, BundleId(i), 0,
                                  SpillRequest{8, i - 1}));
        PlacementPreferences preferences;
        collect_preferences(problem, state, parameter, frequencies,
                            preferences);
        ASSERT_EQ(6u, preferences.size());
        expect_benefit(preferences, x0, 1);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(7), 0, x0.reg()));
        collect_preferences(problem, state, parameter, frequencies,
                            preferences);
        ASSERT_EQ(5u, preferences.size());
        for(uint32_t i = 0; i < 5; ++i)
            expect_benefit(preferences, state.spill_region.slot(GPR64Raw, i),
                           i + 2);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x1.reg()));
        collect_preferences(problem, state, parameter, frequencies,
                            preferences);
        ASSERT_EQ(6u, preferences.size());
        expect_benefit(preferences, x1, 1);
    }
}  // namespace cl::jit::allocation
