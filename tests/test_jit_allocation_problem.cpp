#include "jit/regalloc/problem.h"

#include <gtest/gtest.h>

#include "jit_allocation_target.h"
#include <limits>

namespace cl::jit::regalloc
{
    namespace
    {
        using enum AllocationType;
        using enum OccurrenceKind;
        using Anchor = OccurrenceAnchor;
        constexpr InstructionId a(1), b(2), c(3);
        constexpr LiveRangeId first(0), second(1), third(2);
        constexpr BlockEdgeId left(1), right(2);
        using test::gpr;
        using test::target;

        LocationRequirement reg(uint8_t n)
        {
            return LocationRequirement::fixed(PhysicalLocation::reg({gpr, n}));
        }
        LocationRequirement cell(int32_t offset)
        {
            return LocationRequirement::fixed(PhysicalLocation::stack(
                {StackLocationKind::IncomingParameter, offset}));
        }
        Occurrence
        def(InstructionId id, Position p,
            LocationRequirement req = LocationRequirement::any_location())
        {
            return {p, Def, Anchor::result(id), req};
        }
        Occurrence argument(BlockEdgeId edge, size_t index)
        {
            return {6, Use, Anchor::edge_argument(edge, index),
                    LocationRequirement::any_location()};
        }
    }  // namespace

    TEST(JitAllocationProblem, IndexBudgetCountsOverlappingRangesSeparately)
    {
        LiveRangeScan scan;
        EXPECT_TRUE(scan.fits_index_limits());
        constexpr Position end = (Position{1} << 31) - 4;
        for(InstructionId id: {a, b})
            scan.live_ranges.push_back(
                {GPR64Raw,
                 {def(id, 1),
                  {end, Use, Anchor::operand(c, id.value()),
                   LocationRequirement::any_location()}}});
        EXPECT_TRUE(scan.fits_index_limits());
        ++scan.live_ranges.back().occurrences.back().position;
        EXPECT_FALSE(scan.fits_index_limits());
        scan.live_ranges.front().occurrences.back().position =
            std::numeric_limits<Position>::max() - 2;
        EXPECT_FALSE(scan.fits_index_limits());
    }

    TEST(JitAllocationProblem, SharedSuccessorAndRepeatedValue)
    {
        LiveRangeScan scan{{{GPR64Raw,
                             {def(a, 1), argument(left, 0), argument(left, 1),
                              argument(right, 0)}},
                            {GPR64Raw, {def(b, 9)}},
                            {GPR64Raw, {def(c, 9)}}},
                           {{{first, 1}, {second, 0}},
                            {{first, 2}, {third, 0}},
                            {{first, 3}, {second, 0}}}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_EQ(scan.occurrence(scan.connections[0].source).anchor,
                  Anchor::edge_argument(left, 0));
        EXPECT_EQ(scan.occurrence(scan.connections[0].destination).anchor,
                  Anchor::result(b));
        EXPECT_NE(scan.connections[0].source, scan.connections[2].source);
        EXPECT_EQ(scan.connections[0].destination,
                  scan.connections[2].destination);
        EXPECT_EQ(scan.range(first).interval(), (Interval{1, 7}));
        scan.connections[1].destination = {second, 0};
        EXPECT_FALSE(well_formed(target, scan));
        scan.connections[1].destination = {third, 0};
        scan.connections[1].source = {first, 1};
        EXPECT_FALSE(well_formed(target, scan));
        scan.connections[1].source = {first, 2};
        scan.live_ranges[2].occurrences.front().position = 11;
        EXPECT_FALSE(well_formed(target, scan));
        scan.live_ranges[2].occurrences.front().position = 9;
        scan.live_ranges[0].occurrences[1].position = 4;
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, ReusedOperandMustMatchResult)
    {
        LiveRangeScan scan{
            {{GPR64Tagged,
              {def(a, 1),
               {4, Use, Anchor::operand(b, 0),
                LocationRequirement::any_register()},
               {4, Use, Anchor::operand(b, 1),
                LocationRequirement::any_register()}}},
             {GPR64Tagged, {def(b, 5, LocationRequirement::any_register())}}},
            {{{first, 2}, {second, 0}}}};
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        EXPECT_EQ(scan.occurrence(scan.connections.front().source).anchor,
                  Anchor::operand(b, 1));
        EXPECT_EQ(scan.occurrence(scan.connections.front().destination).anchor,
                  Anchor::result(b));
        scan.connections.push_back({{first, 1}, {second, 0}});
        EXPECT_FALSE(well_formed(target, scan));
        scan.connections.pop_back();
        scan.live_ranges[1].type = GPR64Raw;
        EXPECT_FALSE(well_formed(target, scan));
        scan.live_ranges[1].type = GPR64Tagged;
        scan.live_ranges[1].occurrences[0].position = 7;
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, IntermediateUseAndEndpointBounds)
    {
        LiveRangeScan scan{{{GPR64Raw,
                             {def(a, 1),
                              {4, Use, Anchor::operand(b, 0),
                               LocationRequirement::any_register()},
                              {6, Use, Anchor::operand(c, 0),
                               LocationRequirement::any_register()}}},
                            {GPR64Raw, {def(b, 5)}}},
                           {{{first, 1}, {second, 0}}}};
        ASSERT_TRUE(well_formed(target, scan));
        Connection &connection = scan.connections.front();
        EXPECT_EQ(scan.occurrence(connection.source).anchor,
                  Anchor::operand(b, 0));

        connection.source = {third, 0};
        EXPECT_FALSE(well_formed(target, scan));
        connection.source = {first, 3};
        EXPECT_FALSE(well_formed(target, scan));
        connection.source = {first, 1};
        connection.destination = {third, 0};
        EXPECT_FALSE(well_formed(target, scan));
        connection.destination = {second, 1};
        EXPECT_FALSE(well_formed(target, scan));

        connection.destination = {first, 2};
        EXPECT_FALSE(well_formed(target, scan));
        connection.destination = {second, 0};
        scan.live_ranges[0].occurrences[1].anchor = Anchor::operand(c, 1);
        EXPECT_FALSE(well_formed(target, scan));
        scan.live_ranges[0].occurrences = {def(a, 4)};
        connection.source = {first, 0};
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, RangeAndAnchorInvariants)
    {
        const Occurrence use{4, Use, Anchor::operand(b, 0),
                             LocationRequirement::any_register()};
        EXPECT_TRUE(well_formed(target, {}));
        EXPECT_FALSE(well_formed(target, {{{GPR64Raw, {}}}, {}}));
        EXPECT_FALSE(well_formed(target, {{{GPR64Raw, {use}}}, {}}));
        EXPECT_FALSE(well_formed(target, {{{GPR64Raw, {def(a, 4), use}}}, {}}));
        EXPECT_FALSE(well_formed(
            target, {{{GPR64Raw, {def(a, 1), argument(left, 0), use}}}, {}}));
        EXPECT_FALSE(well_formed(target, {{{GPR64Raw, {def(a, 1), use}},
                                           {GPR64Raw, {def(c, 1), use}}},
                                          {}}));
        EXPECT_FALSE(well_formed(
            target,
            {{{GPR64Raw, {def(a, std::numeric_limits<Position>::max())}}},
             {}}));
        EXPECT_FALSE(
            well_formed(target, {{{GPR64Raw, {def(a, 1, reg(16))}}}, {}}));
        EXPECT_FALSE(
            well_formed(target, {{{SIMD64, {def(a, 1, reg(0))}}}, {}}));
        EXPECT_TRUE(
            well_formed(target, {{{GPR64Raw, {def(a, 1, reg(8))}}}, {}}));
    }

    TEST(JitAllocationProblem, FullDemandNeedsOneRegisterAcrossBothPhases)
    {
        LiveRangeScan scan{
            {{GPR64Tagged,
              {def(a, 1), {4, Use, Anchor::operand(b, 0), reg(0)}}},
             {GPR64Raw,
              {{4, Def, Anchor::temporary(b, 0),
                LocationRequirement::any_register()}}},
             {GPR64Raw, {{5, Def, Anchor::clobber(b, 0), reg(1)}}}},
            {}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_FALSE(feasible(target, scan));
        Occurrence &clobber = scan.live_ranges[2].occurrences[0];
        clobber.requirement = reg(0);
        EXPECT_TRUE(feasible(target, scan));
        clobber.requirement = LocationRequirement::any_register();
        EXPECT_FALSE(well_formed(target, scan));
        clobber.requirement = reg(0);
        clobber.position = 4;
        EXPECT_FALSE(well_formed(target, scan));
        clobber.position = 5;
        scan.live_ranges[1].occurrences.push_back(argument(left, 0));
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, CountEachDemandOnceInItsClass)
    {
        LiveRangeScan scan{
            {{GPR64Raw, {def(a, 3, LocationRequirement::any_register())}},
             {GPR64Tagged, {def(b, 3, LocationRequirement::any_register())}},
             {SIMD64, {def(c, 3, LocationRequirement::any_register())}}},
            {}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        scan.live_ranges[2].type = GPR64Raw;
        EXPECT_FALSE(feasible(target, scan));
        scan.live_ranges[2].occurrences[0].requirement =
            LocationRequirement::any_location();
        EXPECT_TRUE(feasible(target, scan));
        for(auto &range: scan.live_ranges)
            range.occurrences[0].requirement = reg(8);
        EXPECT_FALSE(feasible(target, scan));
    }

    TEST(JitAllocationProblem, StackClobberIsALateDefinitionWithoutUses)
    {
        const auto outgoing =
            LocationRequirement::fixed(PhysicalLocation::stack(
                {StackLocationKind::OutgoingCallArgument, 32}));
        LiveRangeScan scan{
            {{GPR64Tagged,
              {def(a, 1), {2, Use, Anchor::operand(b, 0), outgoing}}},
             {GPR64Raw, {{3, Def, Anchor::clobber(b, 0), outgoing}}}},
            {}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        Occurrence &use = scan.live_ranges.front().occurrences.back();
        use.position = 3;
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_FALSE(feasible(target, scan));
        use.requirement = cell(32);
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));

        auto &reservation = scan.live_ranges.back().occurrences;
        reservation.front().position = 2;
        EXPECT_FALSE(well_formed(target, scan));
        reservation.front().anchor = Anchor::temporary(b, 0);
        EXPECT_FALSE(well_formed(target, scan));
        reservation.front() = {3, Def, Anchor::clobber(b, 0), outgoing};
        reservation.push_back({4, Use, Anchor::operand(c, 0), outgoing});
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, StackExtentsAndTimingAreSeparateChecks)
    {
        LiveRangeScan scan{{{GPR64Raw, {def(a, 1, cell(-8))}},
                            {SIMD64, {def(b, 3, cell(-4))}}},
                           {}};
        EXPECT_FALSE(well_formed(target, scan));
        auto &second = scan.live_ranges[1].occurrences[0];
        second.requirement = cell(0);
        EXPECT_TRUE(well_formed(target, scan));
        second.requirement = cell(-8);
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        second.position = 1;
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_FALSE(feasible(target, scan));

        second.requirement = LocationRequirement::fixed(PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, -8}));
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        second.requirement = LocationRequirement::fixed(
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8}));
        EXPECT_FALSE(well_formed(target, scan));
    }
}  // namespace cl::jit::regalloc
