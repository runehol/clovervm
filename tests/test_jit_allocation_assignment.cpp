#include "jit/allocation/assignment.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace cl::jit::allocation
{
    namespace
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        using enum AssignmentStatus;
        constexpr Frequency uniform[] = {{0, 1}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);

        LiveRange definition(uint32_t id, Position position,
                             LocationRequirement requirement)
        {
            return {GPR64,
                    {{position, Def, A::result(InstructionId(id)), requirement,
                      false}}};
        }
    }  // namespace

    TEST(JitAssignment, EmptyProblemCompletes)
    {
        const PackedProblem problem{};
        auto state = initial_allocation_state(test::target, problem, 0);
        EXPECT_EQ(Complete, assign(test::target, problem, uniform, state));
        EXPECT_TRUE(state.pending.empty());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, RotatesOncePerDecisionIncludingFixedPlacements)
    {
        const LiveRangeScan scan{{definition(0, 1, FixedLocation{x0}),
                                  definition(1, 3, AnyRegister{}),
                                  definition(2, 5, AnyRegister{})},
                                 {}};
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        EXPECT_TRUE(state.pending.empty());
        EXPECT_EQ(x0, state.slice_assignment(SliceId(0)));
        EXPECT_EQ(x1, state.slice_assignment(SliceId(1)));
        EXPECT_EQ(x0, state.slice_assignment(SliceId(2)));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, RepeatedConstraintSplits)
    {
        const LiveRangeScan scan{
            {{GPR64,
              {{1, Def, A::result(InstructionId(0)), FixedLocation{x0}, true},
               {4, Use, A::operand(InstructionId(1), 0), FixedLocation{x1},
                true},
               {8, Use, A::operand(InstructionId(2), 0), FixedLocation{x0},
                true}}}},
            {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        const auto &ids = state.partition(BundleId(0)).slices;
        ASSERT_EQ(3u, ids.size());
        EXPECT_EQ(x0, state.slice_assignment(ids[0]));
        EXPECT_EQ(x1, state.slice_assignment(ids[1]));
        EXPECT_EQ(x0, state.slice_assignment(ids[2]));
        EXPECT_TRUE(state.pending.empty());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, EvictsRequeuesAndSpillsContinuation)
    {
        // The long slice takes the only SIMD register first. The minimal
        // definition evicts it, forcing the continuation through memory.
        const LiveRangeScan scan{
            {{SIMD64,
              {{1, Def, A::result(InstructionId(0)), AnyRegister{}, true},
               {8, Use, A::operand(InstructionId(2), 0), AnyRegister{}, true}}},
             {SIMD64,
              {{3, Def, A::result(InstructionId(1)), AnyRegister{}, true}}}},
            {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Complete, assign(test::target, problem, uniform, state));
        ASSERT_TRUE(state.pending.empty());
        EXPECT_GT(state.conflict_marks.generation, 0u);
        const auto reg = PhysicalLocation::reg(test::simds[0]);
        EXPECT_EQ(reg, state.slice_assignment(SliceId(1)));
        const auto &ids = state.partition(BundleId(0)).slices;
        ASSERT_EQ(3u, ids.size());
        ASSERT_EQ(1u, state.spill_region.count(SIMD64));
        EXPECT_EQ(reg, state.slice_assignment(ids.front()));
        EXPECT_EQ(state.spill_region.slot(SIMD64, 0),
                  state.slice_assignment(ids[1]));
        EXPECT_EQ(reg, state.slice_assignment(ids.back()));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, InfeasibleFixedConflictIsBlocked)
    {
        const LiveRangeScan scan{{definition(0, 1, FixedLocation{x0}),
                                  definition(1, 1, FixedLocation{x0})},
                                 {}};
        ASSERT_TRUE(well_formed(test::target, scan));
        ASSERT_FALSE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(Blocked, assign(test::target, problem, uniform, state));
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(SliceId(1), state.pending.top());
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAssignment, FrameOverflowLeavesFailedSlicePending)
    {
        const LiveRangeScan scan{{definition(0, 1, FixedLocation{x0}),
                                  definition(1, 1, FixedLocation{x1}),
                                  definition(2, 1, AnyLocation{})},
                                 {}};
        ASSERT_TRUE(feasible(test::target, scan));
        const auto problem = finalize(test::target, scan, pack(scan), uniform);
        auto state = initial_allocation_state(test::target, problem, INT32_MIN);
        ASSERT_EQ(FrameOverflow, assign(test::target, problem, uniform, state));
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(SliceId(2), state.pending.top());
        EXPECT_EQ(INT32_MIN, state.spill_region.boundary());
        EXPECT_EQ(0u, state.spill_region.count(GPR64));
        test::check_assignment(test::target, problem, state);
    }
}  // namespace cl::jit::allocation
