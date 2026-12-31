#include "jit/regalloc/place.h"
#include "jit/regalloc/placement_search.h"
#include "jit/regalloc/split.h"

#include "allocation_differential/placement.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace cl::jit::regalloc
{
    namespace
    {
        using differential::try_place;
        using enum OccurrenceKind;
        using enum AllocationType;
        using A = OccurrenceAnchor;
        constexpr Frequency frequencies[] = {{0, 1}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);

        LiveRange definition(uint32_t id, Position p)
        {
            return {GPR64Raw,
                    {{p, Def, A::result(InstructionId(id)),
                      LocationRequirement::any_location()}}};
        }

        LiveRange through(uint32_t id, LocationRequirement first,
                          LocationRequirement last)
        {
            return {GPR64Raw,
                    {{1, Def, A::result(InstructionId(id)), first},
                     {8, Use, A::operand(InstructionId(id + 100), 0), last}}};
        }
    }  // namespace

    TEST(JitPlacementSearch, CallerDiscardsProbesAfterEachDecision)
    {
        LiveRangeScan scan{{definition(0, 3), definition(1, 7),
                            definition(2, 5),
                            through(3, LocationRequirement::any_register(),
                                    LocationRequirement::any_register()),
                            definition(4, 7)},
                           {}};
        // Minimal register demands block eviction by the flexible slice.
        for(size_t i = 0; i < 3; ++i)
            scan.live_ranges[i].occurrences.front().requirement =
                LocationRequirement::any_register();
        // A non-deferred search retains the x0 miss even when x1 is free.
        scan.live_ranges.back().occurrences.front().requirement =
            LocationRequirement::any_register();
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(2), 0, x1.reg()));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(3), frequencies, 1));
        ASSERT_EQ(2u, search.conflicts.size());
        EXPECT_EQ(x1, search.conflicts[0].location);
        auto &saved = search.conflicts[1];
        EXPECT_EQ(x0, saved.location);
        EXPECT_EQ(SliceId(0), saved.current.owner);
        // After eviction fails, the original iterator
        // must still report the second conflict after both summaries.
        EXPECT_FALSE(search.choose_eviction(state, SliceId(3)));
        ASSERT_EQ(2u, search.conflicts.size());
        const auto second = saved.remaining.next();
        ASSERT_TRUE(second);
        EXPECT_EQ(SliceId(1), second->owner);
        EXPECT_FALSE(saved.remaining.next());
        search.conflicts.clear();

        const auto free = search.find_free_placement(
            test::target, problem, state, SliceId(4), frequencies, 0);
        ASSERT_TRUE(free);
        EXPECT_EQ(x1, free->location);
        EXPECT_EQ(1u, free->insertion_index);
        EXPECT_EQ(1u, search.conflicts.size());
    }

    TEST(JitPlacementSearch, LowerMaximumOutweighsFewerVictims)
    {
        LiveRangeScan scan{{definition(0, 3), definition(1, 7),
                            through(2, LocationRequirement::any_register(),
                                    LocationRequirement::any_location()),
                            through(3, LocationRequirement::any_register(),
                                    LocationRequirement::any_register())},
                           {}};
        // x0 has two zero-weight owners. x1 has one owner with half the
        // incoming weight. Both permit eviction and x1 is probed first.
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(2), 0, x1.reg()));

        PlacementSearch search;
        const SliceId incoming(3);
        ASSERT_FALSE(search.find_free_placement(test::target, problem, state,
                                                incoming, frequencies, 1));
        const auto winner = search.choose_eviction(state, incoming);
        ASSERT_EQ(x0, winner);
        search.conflicts.clear();
        const EvictedSlices victims = place(state, problem, incoming, *winner);
        EXPECT_FALSE(state.slice_assignment(SliceId(0)));
        EXPECT_FALSE(state.slice_assignment(SliceId(1)));
        EXPECT_EQ(x1, state.slice_assignment(SliceId(2)));
        EXPECT_EQ(x0, state.slice_assignment(incoming));
        EXPECT_EQ(2u, victims.size());
    }

    TEST(JitPlacementSearch, CountsOwnersOnceThenUsesProbeOrder)
    {
        LiveRangeScan scan{{definition(0, 1), definition(1, 7),
                            definition(2, 3), definition(3, 5),
                            through(4, LocationRequirement::any_register(),
                                    LocationRequirement::any_register())},
                           {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}};
        scan.live_ranges[0].occurrences.push_back(
            {4, Use, A::edge_argument(BlockEdgeId(0), 0),
             LocationRequirement::any_location()});
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x1.reg()));
        PlacementSearch search;
        const SliceId incoming(3);
        // x0 has two overlapping hits but only one owner, tying x1.
        for(uint64_t rotation: {0u, 1u})
        {
            ASSERT_FALSE(search.find_free_placement(
                test::target, problem, state, incoming, frequencies, rotation));
            EXPECT_EQ(rotation == 0 ? x0 : x1,
                      search.choose_eviction(state, incoming));
            search.conflicts.clear();
        }
        // Adding a second owner to x1 breaks the tie even when x1 goes first.
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(2), 0, x1.reg()));
        ASSERT_FALSE(search.find_free_placement(test::target, problem, state,
                                                incoming, frequencies, 1));
        EXPECT_EQ(x0, search.choose_eviction(state, incoming));
    }

    TEST(JitPlacementSearch, FixedAndIncompatibleBypassFlexibleOrder)
    {
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        const LiveRangeScan scan{{definition(0, 3),
                                  through(1, LocationRequirement::fixed(x0),
                                          LocationRequirement::any_register()),
                                  through(2, LocationRequirement::fixed(x0),
                                          LocationRequirement::fixed(x1)),
                                  through(3, LocationRequirement::fixed(cell),
                                          LocationRequirement::any_location())},
                                 {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(1), frequencies, 1));
        ASSERT_EQ(1u, search.conflicts.size());
        EXPECT_EQ(x0, search.conflicts.front().location);
        search.conflicts.clear();
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(2), frequencies, 0));
        EXPECT_TRUE(search.conflicts.empty());
        const auto free = search.find_free_placement(
            test::target, problem, state, SliceId(3), frequencies, 0);
        ASSERT_TRUE(free);
        EXPECT_EQ(cell, free->location);
    }

    TEST(JitPlacementSearch, DeferredReusesSlotsBeforeReportingExhaustion)
    {
        const LiveRangeScan scan{
            {definition(0, 3), definition(1, 5), definition(2, 7),
             through(3, LocationRequirement::any_location(),
                     LocationRequirement::any_location()),
             definition(4, 11)},
            {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x1.reg()));
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(2), 0,
                              differential::SpillRequest{8, 0}));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(3), frequencies, 0));
        EXPECT_TRUE(search.conflicts.empty());
        EXPECT_EQ(1u, state.spill_region.count(GPR64Raw));
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(4), 0,
                              differential::SpillRequest{8, 1}));
        const auto free = search.find_free_placement(
            test::target, problem, state, SliceId(3), frequencies, 0);
        ASSERT_TRUE(free);
        EXPECT_EQ(state.spill_region.slot(GPR64Raw, 1), free->location);
        EXPECT_TRUE(search.conflicts.empty());
    }

    TEST(JitPlacementSearch, FallbackUsesUnscaledBenefitAndRequirement)
    {
        LiveRangeScan scan{{through(0, LocationRequirement::any_location(),
                                    LocationRequirement::any_location()),
                            through(1, LocationRequirement::any_location(),
                                    LocationRequirement::any_location()),
                            through(2, LocationRequirement::fixed(x0),
                                    LocationRequirement::fixed(x1)),
                            definition(3, 3), definition(4, 5)},
                           {}};
        scan.live_ranges[1].occurrences.front().requirement =
            LocationRequirement::any_location(
                RegisterPreference::PreferRegister);
        scan.live_ranges[1].occurrences.back().position = 2052;
        scan.live_ranges[3].occurrences.front().requirement =
            LocationRequirement::any_register();
        scan.live_ranges[4].occurrences.front().requirement =
            LocationRequirement::fixed(x0);
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        const auto state = initial_allocation_state(test::target, problem, 0);
        EXPECT_EQ(Fallback::Spill, fallback(state.slice(SliceId(0))));
        EXPECT_EQ(0u, state.slice(SliceId(1)).eviction_priority.weight);
        EXPECT_EQ(Fallback::Split, fallback(state.slice(SliceId(1))));
        EXPECT_EQ(Fallback::Split, fallback(state.slice(SliceId(2))));
        EXPECT_EQ(Fallback::Blocked, fallback(state.slice(SliceId(3))));
        EXPECT_EQ(Fallback::Blocked, fallback(state.slice(SliceId(4))));
    }

    TEST(JitPlacementSearch, SpillPrefersIncomingSlotAfterFailedEviction)
    {
        LiveRangeScan scan{{definition(0, 3), definition(1, 8),
                            definition(2, 8),
                            through(3, LocationRequirement::any_location(),
                                    LocationRequirement::any_location())},
                           {}};
        for(uint32_t i: {1u, 2u})
            scan.live_ranges[i].occurrences.front().requirement =
                LocationRequirement::any_register();
        scan.live_ranges[3].occurrences.back().requirement =
            LocationRequirement::any_location(
                RegisterPreference::PreferRegister);
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        const SliceId id =
            split(test::target, problem, state, SliceId(3), {1, 8}).right;
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(0), 0,
                              differential::SpillRequest{8, 0}));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x0.reg()));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(2), 0, x1.reg()));
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(3), 0,
                              differential::SpillRequest{8, 1}));

        PlacementSearch search;
        ASSERT_FALSE(search.find_free_placement(test::target, problem, state,
                                                id, frequencies, 0));
        ASSERT_FALSE(search.choose_eviction(state, id));
        ASSERT_EQ(Fallback::Spill, fallback(state.slice(id)));
        const auto free = search.find_free_spill(problem, state, id);
        ASSERT_TRUE(free);
        search.conflicts.clear();
        EXPECT_EQ(2u, state.spill_region.count(GPR64Raw));
        EXPECT_EQ(state.spill_region.slot(GPR64Raw, 1), free->location);
        EXPECT_EQ(1u, free->insertion_index);
        place(state, problem, id, *free);
        EXPECT_EQ(free->location, state.slice_assignment(id));
    }

    TEST(JitPlacementSearch, DeferredSearchNeverGrowsTheFrame)
    {
        const LiveRangeScan scan{
            {definition(0, 3), definition(1, 5),
             through(2, LocationRequirement::any_location(),
                     LocationRequirement::any_location())},
            {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        PlacementSearch search;
        for(int32_t boundary: {0, INT32_MIN})
        {
            auto state =
                initial_allocation_state(test::target, problem, boundary);
            ASSERT_TRUE(try_place(test::target, problem, state, BundleId(0), 0,
                                  x0.reg()));
            ASSERT_TRUE(try_place(test::target, problem, state, BundleId(1), 0,
                                  x1.reg()));
            const SliceId id(2);
            ASSERT_FALSE(search.find_free_placement(test::target, problem,
                                                    state, id, frequencies, 0));
            ASSERT_EQ(Fallback::Spill, fallback(state.slice(id)));
            EXPECT_FALSE(search.find_free_spill(problem, state, id));
            EXPECT_EQ(boundary, state.spill_region.boundary());
            EXPECT_EQ(0u, state.spill_region.count(GPR64Raw));
        }
    }
}  // namespace cl::jit::regalloc
