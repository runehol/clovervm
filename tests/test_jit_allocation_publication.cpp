#include "jit/regalloc/publication.h"

#include "jit/regalloc/assignment.h"
#include "jit/regalloc/split.h"
#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>

namespace cl::jit::regalloc
{
    namespace
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationType;
        constexpr Frequency uniform[] = {{0, 1}};
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const auto x2 = PhysicalLocation::reg({RegisterClass::GPR, 2});
        const auto fixed = LocationRequirement::fixed;

        PackedProblem prepare(const LiveRangeScan &scan)
        {
            EXPECT_TRUE(well_formed(test::target, scan));
            return finalize(test::target, scan, pack(scan), uniform);
        }
    }  // namespace

    TEST(JitAllocationPublication, RepeatedReceiversReadOneIncomingRegister)
    {
        const InstructionId call(1);
        const auto problem =
            prepare({{{GPR64Tagged,
                       {{1, Def, A::result(InstructionId(0)), fixed(x1)},
                        {2, Use, A::operand(call, 0), fixed(x0)},
                        {2, Use, A::operand(call, 1), fixed(x1)},
                        {2, Use, A::operand(call, 2), fixed(x2)}}}},
                     {}});
        auto state = initial_allocation_state(test::target, problem, 0);
        SliceId tail = state.partition(BundleId(0)).slices.front();
        for(OccurrenceIndex k = 1; k <= 3; ++k)
            tail = split(test::target, problem, state, tail, {k, 2}).right;
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        test::check_assignment(test::target, problem, state);

        const auto published = test::publish_and_check(problem, state);
        EXPECT_EQ(4u, published.occurrence_assignments.size());
        EXPECT_EQ(x1, published.occurrence_assignments.at(A::operand(call, 1)));
        ASSERT_EQ(1u, published.transfer_plan.splits.size());
        const ParallelTransfer expected{{GPR64Tagged, x1, x0},
                                        {GPR64Tagged, x1, x2}};
        EXPECT_TRUE(std::ranges::is_permutation(
            expected, published.transfer_plan.splits.at(2)));
    }

    TEST(JitAllocationPublication, DifferentBundlesContributeOneParallelSwap)
    {
        const InstructionId use(2);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {2, Use, A::operand(use, 0), fixed(x1)}}},
                      {GPR64Tagged,
                       {{1, Def, A::result(InstructionId(1)), fixed(x1)},
                        {2, Use, A::operand(use, 1), fixed(x0)}}}},
                     {}});
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        const auto published = test::publish_and_check(problem, state);
        ASSERT_EQ(1u, published.transfer_plan.splits.size());
        const ParallelTransfer expected{{GPR64Raw, x0, x1},
                                        {GPR64Tagged, x1, x0}};
        EXPECT_TRUE(std::ranges::is_permutation(
            expected, published.transfer_plan.splits.at(2)));
    }

    TEST(JitAllocationPublication, IndependentDefinitionsAndIdentityNeedNoMoves)
    {
        const InstructionId op(1);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {2, Use, A::operand(op, 0), fixed(x0)}}},
                      {GPR64Raw, {{3, Def, A::result(op), fixed(x1)}}}},
                     {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        const auto parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {2, std::nullopt});
        split(test::target, problem, state, parts.left, {1, 2});
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        const auto published = test::publish_and_check(problem, state);
        EXPECT_EQ(3u, published.occurrence_assignments.size());
        EXPECT_TRUE(published.transfer_plan.splits.empty());
        EXPECT_TRUE(published.transfer_plan.edges.empty());
    }

    TEST(JitAllocationPublication, StackAliasesNeedNoSplitOrEdgeTransfer)
    {
        const auto local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        const auto spill =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        const auto def = A::result(InstructionId(0));
        const auto argument = A::edge_argument(BlockEdgeId(0), 0);
        const auto parameter = A::result(InstructionId(1));
        const auto problem = prepare(
            {{{GPR64Tagged,
               {{1, Def, def, fixed(local)}, {4, Use, argument, fixed(spill)}}},
              {GPR64Tagged, {{7, Def, parameter, fixed(local)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, -8);
        // Force distinct slices even though all three locations alias.
        const SliceId parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {2, std::nullopt});
        split(test::target, problem, state, parts.left, {1, 4});
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));

        const auto published = test::publish_and_check(problem, state);
        EXPECT_TRUE(
            published.occurrence_assignments.at(def).exactly_matches(local));
        EXPECT_TRUE(
            published.occurrence_assignments.at(argument).exactly_matches(
                spill));
        EXPECT_TRUE(
            published.occurrence_assignments.at(parameter).exactly_matches(
                local));
        EXPECT_TRUE(published.transfer_plan.splits.empty());
        EXPECT_TRUE(published.transfer_plan.edges.empty());
    }

    TEST(JitAllocationPublication, LoopBackedgeSwapsOverlappingRanges)
    {
        const BlockEdgeId back(7);
        const auto problem =
            prepare({{{GPR64Raw,
                       {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                        {4, Use, A::edge_argument(back, 1), fixed(x0)}}},
                      {GPR64Raw,
                       {{1, Def, A::result(InstructionId(1)), fixed(x1)},
                        {4, Use, A::edge_argument(back, 0), fixed(x1)}}}},
                     {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
                      {{LiveRangeId(1), 1}, {LiveRangeId(0), 0}}}});
        ASSERT_EQ(2u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        const auto published = test::publish_and_check(problem, state);
        ASSERT_EQ(1u, published.transfer_plan.edges.size());
        const ParallelTransfer expected{{GPR64Raw, x0, x1}, {GPR64Raw, x1, x0}};
        EXPECT_TRUE(std::ranges::is_permutation(
            expected, published.transfer_plan.edges.at(back)));
    }

    TEST(JitAllocationPublication, RepeatedArgumentsOmitOnlyTheCoalescedBinding)
    {
        const BlockEdgeId edge(3);
        const auto problem = prepare(
            {{{GPR64Tagged,
               {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                {4, Use, A::edge_argument(edge, 0), fixed(x0)},
                {4, Use, A::edge_argument(edge, 1), fixed(x0)},
                {4, Use, A::edge_argument(edge, 2), fixed(x0)}}},
              {GPR64Tagged, {{7, Def, A::result(InstructionId(1)), fixed(x0)}}},
              {GPR64Tagged, {{7, Def, A::result(InstructionId(2)), fixed(x1)}}},
              {GPR64Tagged,
               {{7, Def, A::result(InstructionId(3)), fixed(x2)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
              {{LiveRangeId(0), 2}, {LiveRangeId(2), 0}},
              {{LiveRangeId(0), 3}, {LiveRangeId(3), 0}}}});
        ASSERT_EQ(3u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        const auto published = test::publish_and_check(problem, state);
        ASSERT_EQ(1u, published.transfer_plan.edges.size());
        const ParallelTransfer expected{{GPR64Tagged, x0, x1},
                                        {GPR64Tagged, x0, x2}};
        EXPECT_TRUE(std::ranges::is_permutation(
            expected, published.transfer_plan.edges.at(edge)));
    }

    TEST(JitAllocationPublication, SplitPackedEndpointsMoveOnlyOnTheirEdge)
    {
        const BlockEdgeId taken(4), other(5);
        const auto problem = prepare(
            {{{GPR64Raw,
               {{1, Def, A::result(InstructionId(0)), fixed(x0)},
                {4, Use, A::edge_argument(taken, 0), fixed(x0)},
                {4, Use, A::edge_argument(other, 0), fixed(x0)}}},
              {GPR64Raw, {{7, Def, A::result(InstructionId(1)), fixed(x1)}}},
              {GPR64Raw, {{11, Def, A::result(InstructionId(2)), fixed(x0)}}}},
             {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}},
              {{LiveRangeId(0), 2}, {LiveRangeId(2), 0}}}});
        ASSERT_EQ(1u, problem.bundles.size());
        auto state = initial_allocation_state(test::target, problem, 0);
        const SliceId parent = state.partition(BundleId(0)).slices.front();
        const auto parts =
            split(test::target, problem, state, parent, {3, std::nullopt});
        split(test::target, problem, state, parts.right, {4, std::nullopt});
        ASSERT_EQ(AssignmentStatus::Complete,
                  assign(test::target, problem, uniform, state));
        const auto published = test::publish_and_check(problem, state);
        EXPECT_TRUE(published.transfer_plan.splits.empty());
        ASSERT_EQ(1u, published.transfer_plan.edges.size());
        EXPECT_EQ((ParallelTransfer{{GPR64Raw, x0, x1}}),
                  published.transfer_plan.edges.at(taken));
    }
}  // namespace cl::jit::regalloc
