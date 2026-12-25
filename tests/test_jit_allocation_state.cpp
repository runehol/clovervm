#include "jit/allocation/allocation_state.h"

#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <variant>

namespace cl::jit::allocation
{
    namespace
    {
        PackedProblem pack_example()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr Frequency frequencies[] = {{0, 1}, {8, 10}};
            const FixedLocation x0{PhysicalLocation::reg(test::gprs[0])};
            const FixedLocation x1{PhysicalLocation::reg(test::gprs[1])};
            // The edge joins disjoint ranges with incompatible fixed locations.
            const LiveRangeScan scan{
                {{AllocationType::GPR64,
                  {{1, Def, A::result(InstructionId(0)), AnyLocation{}, false},
                   {4, Use, A::edge_argument(BlockEdgeId(0), 0), x0, true}}},
                 {AllocationType::GPR64,
                  {{9, Def, A::result(InstructionId(1)), x1, true}}},
                 {AllocationType::GPR64,
                  {{11, Def, A::result(InstructionId(2)), x0, true}}},
                 {AllocationType::TaggedGPR64,
                  {{13, Def, A::result(InstructionId(3)), AnyLocation{},
                    true}}}},
                {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }
    }  // namespace

    TEST(JitAllocationState, EmptyProblem)
    {
        const AllocationState state =
            initial_allocation_state(test::target, {});
        EXPECT_TRUE(state.slices.empty());
        EXPECT_TRUE(state.slice_assignments.empty());
        EXPECT_TRUE(state.bundle_partitions.empty());
    }

    TEST(JitAllocationState, OneUnassignedWholeSlicePerBundle)
    {
        const PackedProblem problem = pack_example();
        const AllocationState state =
            initial_allocation_state(test::target, problem);
        ASSERT_EQ(3u, problem.bundles.size());
        ASSERT_EQ(problem.bundles.size(), state.bundle_partitions.size());
        ASSERT_EQ(problem.bundles.size(), state.slices.size());
        ASSERT_EQ(state.slices.size(), state.slice_assignments.size());
        for(uint32_t i = 0; i < problem.bundles.size(); ++i)
        {
            const BundleId id(i);
            const Bundle &bundle = problem.bundle(id);
            const BundlePartition &partition = state.partition(id);
            ASSERT_EQ(1u, partition.slices.size());
            const SliceId sid = partition.slices.front();
            ASSERT_LT(sid.value(), state.slices.size());
            const Slice &slice = state.slice(sid);
            EXPECT_EQ(id, slice.bundle);
            EXPECT_EQ(sid, state.owning_slice({id, 0}));
            EXPECT_FALSE(state.slice_assignment(sid));
            EXPECT_EQ(0u, slice.bounds.begin_idx);
            EXPECT_EQ(bundle.occurrences.size(), slice.bounds.end_idx);
            EXPECT_FALSE(slice.bounds.incoming);
            EXPECT_FALSE(slice.bounds.outgoing);
            ASSERT_EQ(0u, slice.coverage.first_interval);
            ASSERT_EQ(bundle.coverage.size() - 1, slice.coverage.last_interval);
            for(IntervalIndex k = 0; k < bundle.coverage.size(); ++k)
                EXPECT_EQ(bundle.coverage[k],
                          slice.coverage.interval(bundle, k));
        }
    }

    TEST(JitAllocationState, CachesPropertiesEvenWhenRequirementsConflict)
    {
        const PackedProblem problem = pack_example();
        const AllocationState state =
            initial_allocation_state(test::target, problem);
        const auto whole = [&](BundleId id) -> const Slice & {
            return state.slice(state.partition(id).slices.front());
        };
        const Slice &conflict = whole(BundleId(0));
        EXPECT_TRUE(conflict.splittable);
        ASSERT_TRUE(std::holds_alternative<Incompatible>(conflict.requirement));
        EXPECT_EQ(2u, std::get<Incompatible>(conflict.requirement).index);
        // Marked occurrences have frequencies 1 and 10 over five occupied
        // positions.
        EXPECT_EQ((EvictionPriority{EvictionRank::Flexible, 11 * 1024 / 5}),
                  conflict.priority);

        const Slice &fixed = whole(BundleId(1));
        EXPECT_FALSE(fixed.splittable);
        const auto &req = std::get<LocationRequirement>(fixed.requirement);
        EXPECT_EQ(PhysicalLocation::reg(test::gprs[0]),
                  std::get<FixedLocation>(req).location);
        EXPECT_EQ((EvictionPriority{EvictionRank::UnsplittableFixed, 0}),
                  fixed.priority);

        const Slice &flexible = whole(BundleId(2));
        EXPECT_FALSE(flexible.splittable);
        EXPECT_TRUE(std::holds_alternative<AnyLocation>(
            std::get<LocationRequirement>(flexible.requirement)));
        EXPECT_EQ((EvictionPriority{EvictionRank::Flexible, 10240}),
                  flexible.priority);
    }

    TEST(JitAllocationState, SliceIdsSurviveGrowthOfBothVectors)
    {
        const PackedProblem problem = pack_example();
        AllocationState state;
        const BundleId id(0);
        const SliceId first = state.add_slice(
            make_slice(test::target, problem, id, {0, 1, std::nullopt, 2}));
        const PhysicalLocation x0 = PhysicalLocation::reg(test::gprs[0]);
        state.slice_assignments[first.value()] = x0;
        const size_t slice_capacity = state.slices.capacity();
        const size_t assignment_capacity = state.slice_assignments.capacity();
        while(state.slices.size() <= slice_capacity ||
              state.slice_assignments.size() <= assignment_capacity)
        {
            const SliceId added = state.add_slice(
                make_slice(test::target, problem, id, {1, 1, 2, 4}));
            ASSERT_EQ(state.slices.size(), state.slice_assignments.size());
            EXPECT_EQ(state.slices.size() - 1, added.value());
            EXPECT_FALSE(state.slice_assignment(added));
            EXPECT_EQ(2u,
                      state.slice(added).coverage.length(problem.bundle(id)));
        }
        EXPECT_EQ(0u, state.slice(first).bounds.begin_idx);
        EXPECT_EQ(x0, state.slice_assignment(first));
    }
}  // namespace cl::jit::allocation
