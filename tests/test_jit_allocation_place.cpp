#include "jit/allocation/place.h"
#include "jit/allocation/split.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <optional>
#include <variant>

namespace cl::jit::allocation
{
    namespace
    {
        PackedProblem placement_problem()
        {
            using enum AllocationType;
            using enum OccurrenceKind;
            using A = OccurrenceAnchor;
            constexpr Frequency frequencies[] = {{0, 1}};
            // The edge packs [1,5) and [9,10) together, leaving room for
            // the next bundle in the gap.
            const LiveRangeScan scan{
                {{GPR64,
                  {{1, Def, A::result(InstructionId(0)), AnyLocation{}, false},
                   {4, Use, A::edge_argument(BlockEdgeId(0), 0), AnyLocation{},
                    false}}},
                 {GPR64,
                  {{9, Def, A::result(InstructionId(1)), AnyLocation{},
                    false}}},
                 {GPR64,
                  {{5, Def, A::result(InstructionId(2)), AnyLocation{},
                    false}}},
                 {GPR64,
                  {{11, Def, A::result(InstructionId(3)), AnyLocation{},
                    false}}},
                 {GPR64,
                  {{7, Def, A::result(InstructionId(4)), AnyLocation{},
                    false}}}},
                {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }

        void install_free(AllocationState &state, const PackedProblem &problem,
                          SliceId id, PhysicalLocation location, size_t index)
        {
            const Slice &slice = state.slice(id);
            const ProbeResult result =
                probe(problem.bundle(slice.bundle), slice.coverage,
                      state.occupancy, location);
            const auto *free = std::get_if<FreePlacement>(&result);
            ASSERT_NE(nullptr, free);
            EXPECT_EQ(index, free->insertion_index);
            place(state, problem, id, *free);
            EXPECT_EQ(location, state.slice_assignment(id));
        }
    }  // namespace

    TEST(JitAllocationPlace, InsertsSingleIntervalsAtSavedIndex)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto reg = PhysicalLocation::reg(test::gprs[0]);
        const SliceId a = state.owning_slice({BundleId(1), 0});
        const SliceId b = state.owning_slice({BundleId(2), 0});
        const SliceId c = state.owning_slice({BundleId(3), 0});
        const SliceId root = state.pending.top();
        ASSERT_NE(root, b);
        install_free(state, problem, b, reg, 0);
        EXPECT_EQ(root, state.pending.top());
        install_free(state, problem, a, reg, 0);
        install_free(state, problem, c, reg, 1);
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(root, state.pending.top());
        const Occupancy expected{{{5, 6}, a}, {{7, 8}, c}, {{11, 12}, b}};
        EXPECT_EQ(expected, state.occupancy.lookup(reg));
        EXPECT_TRUE(state.occupancy_scratch.empty());
    }

    TEST(JitAllocationPlace, MergesClippedCoverageAroundExistingSpills)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto slot = state.spill_region.allocate(AllocationType::GPR64);
        ASSERT_TRUE(slot);
        const SliceId parent = state.owning_slice({BundleId(0), 0});
        EXPECT_EQ(parent, state.pending.top());
        const Cut cut{1, 2};
        ASSERT_TRUE(can_split(problem, state, parent, cut));
        const auto [left, right] =
            split(test::target, problem, state, parent, cut);
        const SliceId gap = state.owning_slice({BundleId(1), 0});
        const SliceId tail = state.owning_slice({BundleId(2), 0});
        install_free(state, problem, left, *slot, 0);
        install_free(state, problem, gap, *slot, 1);
        EXPECT_EQ(tail, state.pending.top());
        install_free(state, problem, tail, *slot, 2);
        install_free(state, problem, right, *slot, 1);
        const Occupancy expected{{{1, 2}, left},
                                 {{2, 5}, right},
                                 {{5, 6}, gap},
                                 {{9, 10}, right},
                                 {{11, 12}, tail}};
        EXPECT_EQ(expected, state.occupancy.lookup(*slot));
        EXPECT_TRUE(state.occupancy_scratch.empty());
        EXPECT_FALSE(state.slice_assignment(parent));
        ASSERT_EQ(1u, state.pending.size());
        EXPECT_EQ(state.owning_slice({BundleId(3), 0}), state.pending.top());
        EXPECT_EQ(1u, state.spill_region.count(AllocationType::GPR64));
    }
}  // namespace cl::jit::allocation
