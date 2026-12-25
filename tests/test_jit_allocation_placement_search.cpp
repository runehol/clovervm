#include "jit/allocation/placement_search.h"

#include "allocation_differential/placement.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace cl::jit::allocation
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
            return {
                GPR64,
                {{p, Def, A::result(InstructionId(id)), AnyLocation{}, false}}};
        }

        LiveRange through(uint32_t id, LocationRequirement first,
                          LocationRequirement last)
        {
            return {GPR64,
                    {{1, Def, A::result(InstructionId(id)), first, false},
                     {8, Use, A::operand(InstructionId(id + 100), 0), last,
                      false}}};
        }
    }  // namespace

    TEST(JitPlacementSearch, RetainsResumableConflictsOnlyOnExhaustion)
    {
        const LiveRangeScan scan{
            {definition(0, 3), definition(1, 7), definition(2, 5),
             through(3, AnyRegister{}, AnyRegister{}), definition(4, 7)},
            {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x0));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(2), 0, x1));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(3), frequencies, 1));
        ASSERT_EQ(2u, search.conflicts.size());
        EXPECT_EQ(x1, search.conflicts[0].location);
        auto &saved = search.conflicts[1];
        EXPECT_EQ(x0, saved.location);
        EXPECT_EQ(SliceId(0), saved.first.owner);
        state.conflict_marks.begin_decision(state.slices.size());
        EXPECT_EQ(2u, state.summarize_conflicts(saved).count);
        const auto second = saved.remaining.next();
        ASSERT_TRUE(second);
        EXPECT_EQ(SliceId(1), second->owner);
        EXPECT_FALSE(saved.remaining.next());

        const auto free = search.find_free_placement(
            test::target, problem, state, SliceId(4), frequencies, 0);
        ASSERT_TRUE(free);
        EXPECT_EQ(x1, free->location);
        EXPECT_EQ(1u, free->insertion_index);
        EXPECT_TRUE(search.conflicts.empty());
    }

    TEST(JitPlacementSearch, FixedAndIncompatibleBypassFlexibleOrder)
    {
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        const LiveRangeScan scan{
            {definition(0, 3), through(1, FixedLocation{x0}, AnyRegister{}),
             through(2, FixedLocation{x0}, FixedLocation{x1}),
             through(3, FixedLocation{cell}, AnyLocation{})},
            {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(1), frequencies, 1));
        ASSERT_EQ(1u, search.conflicts.size());
        EXPECT_EQ(x0, search.conflicts.front().location);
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
             through(3, AnyLocation{}, AnyLocation{}), definition(4, 11)},
            {}};
        const auto problem =
            finalize(test::target, scan, pack(scan), frequencies);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(0), 0, x0));
        ASSERT_TRUE(
            try_place(test::target, problem, state, BundleId(1), 0, x1));
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(2), 0,
                              differential::SpillRequest{8, 0}));
        PlacementSearch search;
        EXPECT_FALSE(search.find_free_placement(test::target, problem, state,
                                                SliceId(3), frequencies, 0));
        EXPECT_TRUE(search.conflicts.empty());
        EXPECT_EQ(1u, state.spill_region.count(GPR64));
        ASSERT_TRUE(try_place(test::target, problem, state, BundleId(4), 0,
                              differential::SpillRequest{8, 1}));
        const auto free = search.find_free_placement(
            test::target, problem, state, SliceId(3), frequencies, 0);
        ASSERT_TRUE(free);
        EXPECT_EQ(state.spill_region.slot(GPR64, 1), free->location);
        EXPECT_TRUE(search.conflicts.empty());
    }
}  // namespace cl::jit::allocation
