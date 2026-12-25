#include "jit/allocation/place.h"
#include "jit/allocation/split.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>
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

        PackedProblem eviction_problem()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr Frequency frequencies[] = {{0, 1}};
            LiveRangeScan scan;
            const auto define = [&](Position p, LocationRequirement req,
                                    bool benefit) {
                const auto id = InstructionId(
                    static_cast<uint32_t>(scan.live_ranges.size()));
                scan.live_ranges.push_back(
                    {AllocationType::GPR64,
                     {{p, Def, A::result(id), req, benefit}}});
            };
            const auto connect = [&](Position p) {
                const auto next =
                    static_cast<uint32_t>(scan.live_ranges.size());
                scan.live_ranges.back().occurrences.push_back(
                    {p, Use, A::edge_argument(BlockEdgeId(next), 0),
                     AnyLocation{}, false});
                scan.connections.push_back(
                    {{LiveRangeId(next - 1), 1}, {LiveRangeId(next), 0}});
            };
            // Bundle 0 has two conflicts and two intervals outside the probe.
            define(1, AnyLocation{}, true);
            connect(4);
            define(9, AnyLocation{}, false);
            connect(12);
            define(17, AnyLocation{}, false);
            connect(20);
            define(25, AnyLocation{}, false);
            define(13, AnyLocation{}, false);
            // Bundle 2 has shorter coverage but higher benefit density.
            define(10, AnyLocation{}, true);
            connect(14);
            define(19, AnyLocation{}, true);
            define(11, FixedLocation{PhysicalLocation::reg(test::gprs[1])},
                   false);
            define(15, AnyLocation{}, false);
            define(27, AnyLocation{}, false);
            EXPECT_TRUE(well_formed(test::target, scan));
            return finalize(test::target, scan, pack(scan), frequencies);
        }

        ConflictSummary conflicts(AllocationState &state,
                                  const PackedProblem &problem, SliceId id,
                                  PhysicalLocation location)
        {
            const Slice &slice = state.slice(id);
            return state.summarize_conflicts(std::get<ConflictProbe>(
                probe(problem.bundle(slice.bundle), slice.coverage,
                      state.occupancy, location)));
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
            test::check_assignment(problem, state);
            EXPECT_EQ(location, state.slice_assignment(id));
        }
    }  // namespace

    TEST(JitAllocationPlace, InsertsSingleIntervalsAtSavedIndex)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(problem, state);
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
        test::check_assignment(problem, state);
        const auto slot = state.spill_region.allocate(AllocationType::GPR64);
        ASSERT_TRUE(slot);
        const SliceId parent = state.owning_slice({BundleId(0), 0});
        EXPECT_EQ(parent, state.pending.top());
        const Cut cut{1, 2};
        ASSERT_TRUE(can_split(problem, state, parent, cut));
        const auto [left, right] =
            split(test::target, problem, state, parent, cut);
        test::check_assignment(problem, state);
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

    TEST(JitAllocationPlace, ReconstructsFixedStackOccupancyAcrossEviction)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        constexpr Frequency frequencies[] = {{0, 1}};
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        const LiveRangeScan scan{{{AllocationType::GPR64,
                                   {{1, Def, A::result(InstructionId(0)),
                                     FixedLocation{cell}, false},
                                    {6, Use, A::operand(InstructionId(3), 0),
                                     AnyLocation{}, false}}},
                                  {AllocationType::GPR64,
                                   {{3, Def, A::result(InstructionId(1)),
                                     FixedLocation{cell}, false}}}},
                                 {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const SliceId victim = state.owning_slice({BundleId(0), 0});
        const SliceId fixed = state.owning_slice({BundleId(1), 0});
        install_free(state, problem, victim, cell, 0);
        state.conflict_marks.begin_decision(state.slices.size());
        const auto summary = conflicts(state, problem, fixed, cell);
        ASSERT_TRUE(permits_eviction(cell, state.slice(fixed).eviction_priority,
                                     summary));
        place(state, problem, fixed, cell);
        test::check_assignment(problem, state);
        EXPECT_EQ(victim, state.pending.top());
    }

    TEST(JitAllocationPlace, EvictsWholeOwnerForSingleInterval)
    {
        const PackedProblem problem = eviction_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(problem, state);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const SliceId victim = state.owning_slice({BundleId(0), 0});
        const SliceId fixed = state.owning_slice({BundleId(3), 0});
        install_free(state, problem, victim, x1, 0);
        ASSERT_EQ(fixed, state.pending.top());
        state.conflict_marks.begin_decision(state.slices.size());
        const ConflictSummary summary = conflicts(state, problem, fixed, x1);
        ASSERT_EQ(1u, summary.count);
        ASSERT_TRUE(permits_eviction(x1, state.slice(fixed).eviction_priority,
                                     summary));
        place(state, problem, fixed, x1);
        test::check_assignment(problem, state);
        const Occupancy expected{{{11, 12}, fixed}};
        EXPECT_EQ(expected, state.occupancy.lookup(x1));
        EXPECT_EQ(x1, state.slice_assignment(fixed));
        EXPECT_FALSE(state.slice_assignment(victim));
        ASSERT_EQ(5u, state.pending.size());
        EXPECT_EQ(victim, state.pending.top());
    }

    TEST(JitAllocationPlace, RequeuesEachVictimOnceAndPreservesOtherLocations)
    {
        const PackedProblem problem = eviction_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(problem, state);
        const auto x0 = PhysicalLocation::reg(test::gprs[0]);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const SliceId long_victim = state.owning_slice({BundleId(0), 0});
        const SliceId short_victim = state.owning_slice({BundleId(1), 0});
        const SliceId incoming = state.owning_slice({BundleId(2), 0});
        const SliceId fixed = state.owning_slice({BundleId(3), 0});
        const SliceId gap = state.owning_slice({BundleId(4), 0});
        const SliceId tail = state.owning_slice({BundleId(5), 0});
        install_free(state, problem, long_victim, x0, 0);
        install_free(state, problem, short_victim, x0, 2);
        install_free(state, problem, gap, x0, 3);
        install_free(state, problem, tail, x0, 6);
        install_free(state, problem, fixed, x1, 0);
        ASSERT_EQ(incoming, state.pending.top());
        EXPECT_GT(state.slice(long_victim).allocation_priority,
                  state.slice(incoming).allocation_priority);
        const EvictionPriority incoming_eviction_priority =
            state.slice(incoming).eviction_priority;
        state.conflict_marks.begin_decision(state.slices.size());
        const ConflictSummary rejected =
            conflicts(state, problem, incoming, x1);
        ASSERT_FALSE(
            permits_eviction(x1, incoming_eviction_priority, rejected));
        const ConflictSummary accepted =
            conflicts(state, problem, incoming, x0);
        ASSERT_EQ(2u, accepted.count);
        ASSERT_TRUE(permits_eviction(x0, incoming_eviction_priority, accepted));
        place(state, problem, incoming, x0);
        test::check_assignment(problem, state);

        const Occupancy expected{{{10, 15}, incoming},
                                 {{15, 16}, gap},
                                 {{19, 20}, incoming},
                                 {{27, 28}, tail}};
        const Occupancy unchanged{{{11, 12}, fixed}};
        EXPECT_EQ(expected, state.occupancy.lookup(x0));
        EXPECT_EQ(unchanged, state.occupancy.lookup(x1));
        EXPECT_EQ(x1, state.slice_assignment(fixed));
        for(SliceId id: {incoming, gap, tail})
            EXPECT_EQ(x0, state.slice_assignment(id));
        EXPECT_TRUE(state.occupancy_scratch.empty());
        ASSERT_EQ(2u, state.pending.size());
        for(SliceId id: {long_victim, short_victim})
        {
            EXPECT_FALSE(state.slice_assignment(id));
            EXPECT_EQ(id, state.pending.top());
            state.pending.remove(id);
        }
        EXPECT_TRUE(state.pending.empty());
    }

    TEST(JitAllocationPlace, GeneratedHistoriesWithFragmentedCoverage)
    {
        test::check_histories(test::target, eviction_problem(), 0);
        test::check_histories(test::target, placement_problem(), 0);
    }
}  // namespace cl::jit::allocation
