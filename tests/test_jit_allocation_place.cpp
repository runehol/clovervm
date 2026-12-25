#include "jit/allocation/place.h"
#include "jit/allocation/split.h"

#include "allocation_differential/placement.h"
#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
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
                {{GPR64Raw,
                  {{1, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_location()},
                   {4, Use, A::edge_argument(BlockEdgeId(0), 0),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{9, Def, A::result(InstructionId(1)),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{5, Def, A::result(InstructionId(2)),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{11, Def, A::result(InstructionId(3)),
                    LocationRequirement::any_location()}}},
                 {GPR64Raw,
                  {{7, Def, A::result(InstructionId(4)),
                    LocationRequirement::any_location()}}}},
                {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }

        PackedProblem eviction_problem()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr Frequency frequencies[] = {{0, 1}};
            LiveRangeScan scan;
            const auto define = [&](Position p, LocationRequirement req) {
                const auto id = InstructionId(
                    static_cast<uint32_t>(scan.live_ranges.size()));
                scan.live_ranges.push_back(
                    {AllocationType::GPR64Raw, {{p, Def, A::result(id), req}}});
            };
            const auto connect = [&](Position p) {
                const auto next =
                    static_cast<uint32_t>(scan.live_ranges.size());
                scan.live_ranges.back().occurrences.push_back(
                    {p, Use, A::edge_argument(BlockEdgeId(next), 0),
                     LocationRequirement::any_location()});
                scan.connections.push_back(
                    {{LiveRangeId(next - 1), 1}, {LiveRangeId(next), 0}});
            };
            // Bundle 0 has two conflicts and two intervals outside the probe.
            define(1, LocationRequirement::any_location(
                          RegisterPreference::PreferRegister));
            connect(4);
            define(9, LocationRequirement::any_location());
            connect(12);
            define(17, LocationRequirement::any_location());
            connect(20);
            define(25, LocationRequirement::any_location());
            define(13, LocationRequirement::any_location());
            // Bundle 2 has shorter coverage but higher benefit density.
            define(10, LocationRequirement::any_location(
                           RegisterPreference::PreferRegister));
            connect(14);
            define(19, LocationRequirement::any_location(
                           RegisterPreference::PreferRegister));
            define(11, LocationRequirement::fixed(
                           PhysicalLocation::reg(test::gprs[1])));
            define(15, LocationRequirement::any_location());
            define(27, LocationRequirement::any_location());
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
            test::check_assignment(test::target, problem, state);
            EXPECT_EQ(location, state.slice_assignment(id));
        }

        void expect_rejected(const PackedProblem &problem,
                             AllocationState &state, BundleId bundle,
                             uint64_t index,
                             differential::PlacementRequest request)
        {
            const auto partitions = state.bundle_partitions;
            const auto assignments = state.slice_assignments;
            const SpillRegion region = state.spill_region;
            ASSERT_FALSE(differential::try_place(test::target, problem, state,
                                                 bundle, index, request));
            EXPECT_EQ(assignments, state.slice_assignments);
            ASSERT_EQ(partitions.size(), state.bundle_partitions.size());
            for(size_t i = 0; i < partitions.size(); ++i)
                EXPECT_EQ(partitions[i].slices,
                          state.bundle_partitions[i].slices);
            EXPECT_EQ(region.boundary(), state.spill_region.boundary());
            for(AllocationType type:
                {AllocationType::GPR32Raw, AllocationType::GPR64Raw,
                 AllocationType::SIMD128})
                EXPECT_EQ(region.count(type), state.spill_region.count(type));
            // With unchanged partitions and assignments, reconstruction also
            // checks the original occupancy and pending queue order.
            test::check_assignment(test::target, problem, state);
        }
    }  // namespace

    TEST(JitAllocationPlace, InsertsSingleIntervalsAtSavedIndex)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(test::target, problem, state);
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

    TEST(JitAllocationPlace, AppendsClippedIntervalsInPlace)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const auto reg = PhysicalLocation::reg(test::gprs[0]);
        const SliceId parent = state.owning_slice({BundleId(0), 0});
        const auto [left, right] =
            split(test::target, problem, state, parent, {1, 2});
        Occupancy &entries = state.occupancy.get_or_create(reg);
        entries.reserve(3);
        install_free(state, problem, left, reg, 0);
        const OccupiedInterval *storage = entries.data();
        install_free(state, problem, right, reg, 1);
        EXPECT_EQ(storage, entries.data());
        const Occupancy expected{
            {{1, 2}, left}, {{2, 5}, right}, {{9, 10}, right}};
        EXPECT_EQ(expected, entries);
    }

    TEST(JitAllocationPlace, MergesClippedCoverageAroundExistingSpills)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(test::target, problem, state);
        const auto slot = state.spill_region.allocate(AllocationType::GPR64Raw);
        ASSERT_TRUE(slot);
        const SliceId parent = state.owning_slice({BundleId(0), 0});
        EXPECT_EQ(parent, state.pending.top());
        const Cut cut{1, 2};
        ASSERT_TRUE(can_split(problem, state, parent, cut));
        const auto [left, right] =
            split(test::target, problem, state, parent, cut);
        test::check_assignment(test::target, problem, state);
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
        EXPECT_EQ(1u, state.spill_region.count(AllocationType::GPR64Raw));
    }

    TEST(JitAllocationPlace, ReconstructsFixedStackOccupancyAcrossEviction)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        constexpr Frequency frequencies[] = {{0, 1}};
        const auto cell =
            PhysicalLocation::stack({StackLocationKind::IncomingParameter, 16});
        const LiveRangeScan scan{{{AllocationType::GPR64Raw,
                                   {{1, Def, A::result(InstructionId(0)),
                                     LocationRequirement::fixed(cell)},
                                    {6, Use, A::operand(InstructionId(3), 0),
                                     LocationRequirement::any_location()}}},
                                  {AllocationType::GPR64Raw,
                                   {{3, Def, A::result(InstructionId(1)),
                                     LocationRequirement::fixed(cell)}}}},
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
        ASSERT_TRUE(
            permits_eviction(state.slice(fixed).eviction_priority, summary));
        place(state, problem, fixed, cell);
        test::check_assignment(test::target, problem, state);
        EXPECT_EQ(victim, state.pending.top());
    }

    TEST(JitAllocationPlace, EvictsWholeOwnerForSingleInterval)
    {
        const PackedProblem problem = eviction_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(test::target, problem, state);
        const auto x1 = PhysicalLocation::reg(test::gprs[1]);
        const SliceId victim = state.owning_slice({BundleId(0), 0});
        const SliceId fixed = state.owning_slice({BundleId(3), 0});
        install_free(state, problem, victim, x1, 0);
        ASSERT_EQ(fixed, state.pending.top());
        state.conflict_marks.begin_decision(state.slices.size());
        const ConflictSummary summary = conflicts(state, problem, fixed, x1);
        ASSERT_EQ(1u, summary.count);
        ASSERT_TRUE(
            permits_eviction(state.slice(fixed).eviction_priority, summary));
        place(state, problem, fixed, x1);
        test::check_assignment(test::target, problem, state);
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
        test::check_assignment(test::target, problem, state);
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
        ASSERT_FALSE(permits_eviction(incoming_eviction_priority, rejected));
        const ConflictSummary accepted =
            conflicts(state, problem, incoming, x0);
        ASSERT_EQ(2u, accepted.count);
        ASSERT_TRUE(permits_eviction(incoming_eviction_priority, accepted));
        place(state, problem, incoming, x0);
        test::check_assignment(test::target, problem, state);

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

    TEST(JitAllocationPlace, CheckedPlacementEvictsRejectsAndRetries)
    {
        using differential::try_place;
        const PackedProblem problem = eviction_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const PhysicalRegister x0 = test::gprs[0];
        const PhysicalRegister x1 = test::gprs[1];
        const BundleId victim(0), fixed(3);
        expect_rejected(problem, state, BundleId(99), 0, x0);
        expect_rejected(problem, state, victim, 1, x0);
        expect_rejected(problem, state, victim, 0, test::simds[0]);
        expect_rejected(problem, state, fixed, 0, x0);
        expect_rejected(problem, state, fixed, 0,
                        differential::SpillRequest{8, 0});
        ASSERT_TRUE(try_place(test::target, problem, state, victim, 0, x1));
        expect_rejected(problem, state, victim, 0, x0);
        ASSERT_TRUE(try_place(test::target, problem, state, fixed, 0, x1));
        EXPECT_EQ(PhysicalLocation::reg(x1),
                  state.slice_assignment(state.owning_slice({fixed, 0})));
        EXPECT_FALSE(state.slice_assignment(state.owning_slice({victim, 0})));
        expect_rejected(problem, state, victim, 0, x1);
        ASSERT_TRUE(try_place(test::target, problem, state, victim, 0, x0));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAllocationPlace, CheckedSpillsRequireMatchingWidthAndCanonicalIndex)
    {
        using differential::SpillRequest;
        using differential::try_place;
        const PackedProblem problem = eviction_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, -16);
        const BundleId first(0), gap(1), overlap(2);
        const SpillRequest slot{8, 0};
        expect_rejected(problem, state, first, 0, SpillRequest{4, 0});
        expect_rejected(problem, state, first, 0, SpillRequest{8, 1});
        ASSERT_TRUE(try_place(test::target, problem, state, first, 0, slot));
        const auto location =
            state.spill_region.slot(AllocationType::GPR64Raw, 0);
        expect_rejected(problem, state, gap, 0,
                        StackExtent{location.stack().byte_offset(), 8});
        expect_rejected(problem, state, gap, 0, SpillRequest{16, 0});
        ASSERT_TRUE(try_place(test::target, problem, state, gap, 0, slot));
        EXPECT_EQ(location,
                  state.slice_assignment(state.owning_slice({gap, 0})));
        // The hotter slice displaces both owners of slot zero. Its own
        // placement keeps that slot occupied and the next index stable.
        ASSERT_TRUE(try_place(test::target, problem, state, overlap, 0, slot));
        EXPECT_EQ(location,
                  state.slice_assignment(state.owning_slice({overlap, 0})));
        EXPECT_FALSE(state.slice_assignment(state.owning_slice({first, 0})));
        EXPECT_FALSE(state.slice_assignment(state.owning_slice({gap, 0})));
        EXPECT_EQ(1u, state.spill_region.count(AllocationType::GPR64Raw));
        test::check_assignment(test::target, problem, state);
        expect_rejected(problem, state, first, 0, slot);
        ASSERT_TRUE(try_place(test::target, problem, state, first, 0,
                              SpillRequest{8, 1}));
        EXPECT_EQ(-32, state.spill_region.boundary());
        test::check_assignment(test::target, problem, state);

        AllocationState full = initial_allocation_state(
            test::target, problem, std::numeric_limits<int32_t>::min());
        expect_rejected(problem, full, first, 0, slot);
    }

    TEST(JitAllocationPlace, CheckedPlacementUsesCurrentPartitionIndices)
    {
        const PackedProblem problem = placement_problem();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const BundleId bundle(0);
        const SliceId parent = state.owning_slice({bundle, 0});
        const auto [left, right] =
            split(test::target, problem, state, parent, {1, 2});
        const PhysicalRegister reg = test::gprs[0];
        ASSERT_TRUE(differential::try_place(test::target, problem, state,
                                            bundle, 1, reg));
        EXPECT_EQ(PhysicalLocation::reg(reg), state.slice_assignment(right));
        EXPECT_FALSE(state.slice_assignment(left));
        EXPECT_FALSE(state.slice_assignment(parent));
        expect_rejected(problem, state, bundle, 1,
                        differential::SpillRequest{8, 0});
        ASSERT_TRUE(differential::try_place(test::target, problem, state,
                                            bundle, 0, reg));
        test::check_assignment(test::target, problem, state);
    }

    TEST(JitAllocationPlace, GeneratedHistoriesWithFragmentedCoverage)
    {
        test::check_histories(test::target, eviction_problem(), 0);
        test::check_histories(test::target, placement_problem(), 0);
    }
}  // namespace cl::jit::allocation
