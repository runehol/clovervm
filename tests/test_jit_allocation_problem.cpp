#include "jit/allocation/problem.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>

namespace cl::jit::allocation
{
    namespace
    {
        using enum AllocationType;
        using enum OccurrenceKind;
        using Anchor = OccurrenceAnchor;
        constexpr InstructionId a(1), b(2), c(3);
        constexpr BlockEdgeId left(1), right(2);
        constexpr RegisterClass gpr = RegisterClass::GPR;
        constexpr RegisterClass simd = RegisterClass::SIMD;
        constexpr std::array gprs{PhysicalRegister(gpr, 0),
                                  PhysicalRegister(gpr, 1)};
        constexpr std::array simds{PhysicalRegister(simd, 0)};
        const AllocationTarget target({gpr, gprs, {{gpr, 16}, {gpr, 17}}},
                                      {simd, simds, {{simd, 30}, {simd, 31}}});

        FixedLocation reg(uint8_t n)
        {
            return {PhysicalLocation::reg({gpr, n})};
        }
        FixedLocation cell(int32_t offset)
        {
            return {PhysicalLocation::stack(
                {StackLocationKind::IncomingParameter, offset})};
        }
        Occurrence def(InstructionId id, Position p,
                       LocationRequirement req = AnyLocation{})
        {
            return {p, Def, Anchor::result(id), req, false};
        }
        Occurrence argument(BlockEdgeId edge, size_t index)
        {
            return {6, Use, Anchor::edge_argument(edge, index), AnyLocation{},
                    false};
        }
    }  // namespace

    TEST(JitAllocationProblem, SharedSuccessorAndRepeatedValue)
    {
        LiveRangeScan scan{{{GPR64,
                             {def(a, 1), argument(left, 0), argument(left, 1),
                              argument(right, 0)}},
                            {GPR64, {def(b, 9)}},
                            {GPR64, {def(c, 9)}}},
                           {BlockEdge{left, 0, b}, BlockEdge{left, 1, c},
                            BlockEdge{right, 0, b}}};
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_EQ(source(scan.connections[0]), Anchor::edge_argument(left, 0));
        EXPECT_EQ(destination(scan.connections[0]), Anchor::result(b));
        EXPECT_NE(source(scan.connections[0]), source(scan.connections[2]));
        EXPECT_EQ(destination(scan.connections[0]),
                  destination(scan.connections[2]));
        EXPECT_EQ(scan.live_ranges[0].interval(), (Interval{1, 7}));
        for(BlockEdge bad:
            {BlockEdge{left, 1, b}, BlockEdge{left, 0, c},
             BlockEdge{right, 1, c}, BlockEdge{left, 1, InstructionId(9)}})
        {
            scan.connections[1] = bad;
            EXPECT_FALSE(well_formed(target, scan));
        }
        scan.connections[1] = BlockEdge{left, 1, c};
        scan.live_ranges[2].occurrences.front().position = 11;
        EXPECT_FALSE(well_formed(target, scan));
        scan.live_ranges[2].occurrences.front().position = 9;
        scan.live_ranges[0].occurrences[1].position = 4;
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, ReusedOperandMustMatchResult)
    {
        LiveRangeScan scan{
            {{TaggedGPR64,
              {def(a, 1),
               {4, Use, Anchor::operand(b, 0), AnyRegister{}, true},
               {4, Use, Anchor::operand(b, 1), AnyRegister{}, true}}},
             {TaggedGPR64, {def(b, 5, AnyRegister{})}}},
            {SameAsInput{b, 1}}};
        EXPECT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        EXPECT_EQ(source(scan.connections.front()), Anchor::operand(b, 1));
        EXPECT_EQ(destination(scan.connections.front()), Anchor::result(b));
        scan.connections.push_back(SameAsInput{b, 0});
        EXPECT_FALSE(well_formed(target, scan));
        scan.connections.pop_back();
        scan.live_ranges[1].type = GPR64;
        EXPECT_FALSE(well_formed(target, scan));
        scan.live_ranges[1].type = TaggedGPR64;
        scan.live_ranges[1].occurrences[0].position = 7;
        EXPECT_FALSE(well_formed(target, scan));
    }

    TEST(JitAllocationProblem, RangeAndAnchorInvariants)
    {
        const Occurrence use{4, Use, Anchor::operand(b, 0), AnyRegister{},
                             true};
        EXPECT_TRUE(well_formed(target, {}));
        EXPECT_FALSE(well_formed(target, {{{GPR64, {}}}, {}}));
        EXPECT_FALSE(well_formed(target, {{{GPR64, {use}}}, {}}));
        EXPECT_FALSE(well_formed(target, {{{GPR64, {def(a, 4), use}}}, {}}));
        EXPECT_FALSE(well_formed(
            target, {{{GPR64, {def(a, 1), argument(left, 0), use}}}, {}}));
        EXPECT_FALSE(well_formed(
            target,
            {{{GPR64, {def(a, 1), use}}, {GPR64, {def(c, 1), use}}}, {}}));
        EXPECT_FALSE(well_formed(
            target,
            {{{GPR64, {def(a, std::numeric_limits<Position>::max())}}}, {}}));
        EXPECT_FALSE(
            well_formed(target, {{{GPR64, {def(a, 1, reg(16))}}}, {}}));
        EXPECT_FALSE(
            well_formed(target, {{{SIMD64, {def(a, 1, reg(0))}}}, {}}));
        EXPECT_TRUE(well_formed(target, {{{GPR64, {def(a, 1, reg(8))}}}, {}}));
    }

    TEST(JitAllocationProblem, FullDemandNeedsOneRegisterAcrossBothPhases)
    {
        LiveRangeScan scan{
            {{TaggedGPR64,
              {def(a, 1), {4, Use, Anchor::operand(b, 0), reg(0), true}}},
             {GPR64, {{4, Def, Anchor::temporary(b, 0), AnyRegister{}, false}}},
             {GPR64, {{5, Def, Anchor::clobber(b, 0), reg(1), false}}}},
            {}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_FALSE(feasible(target, scan));
        Occurrence &clobber = scan.live_ranges[2].occurrences[0];
        clobber.requirement = reg(0);
        EXPECT_TRUE(feasible(target, scan));
        clobber.requirement = AnyRegister{};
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
        LiveRangeScan scan{{{GPR64, {def(a, 3, AnyRegister{})}},
                            {TaggedGPR64, {def(b, 3, AnyRegister{})}},
                            {SIMD64, {def(c, 3, AnyRegister{})}}},
                           {}};
        ASSERT_TRUE(well_formed(target, scan));
        EXPECT_TRUE(feasible(target, scan));
        scan.live_ranges[2].type = GPR64;
        EXPECT_FALSE(feasible(target, scan));
        scan.live_ranges[2].occurrences[0].requirement = AnyLocation{};
        EXPECT_TRUE(feasible(target, scan));
        for(auto &range: scan.live_ranges)
            range.occurrences[0].requirement = reg(8);
        EXPECT_FALSE(feasible(target, scan));
    }

    TEST(JitAllocationProblem, StackExtentsAndTimingAreSeparateChecks)
    {
        LiveRangeScan scan{
            {{GPR64, {def(a, 1, cell(-8))}}, {SIMD64, {def(b, 3, cell(-4))}}},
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
    }
}  // namespace cl::jit::allocation
