#include "bytecode/code_object.h"
#include "jit/allocation/allocation_state.h"
#include "jit/allocation/allocator_internal.h"
#include "jit/allocation/split.h"
#include "jit/transfer_storage.h"

#include "jit_allocation_reference.h"
#include "jit_allocation_target.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <variant>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        PackedProblem pack_example()
        {
            using A = OccurrenceAnchor;
            using enum OccurrenceKind;
            constexpr Frequency frequencies[] = {{0, 1}, {8, 10}};
            const auto x0 = LocationRequirement::fixed(
                PhysicalLocation::reg(test::gprs[0]));
            const auto x1 = LocationRequirement::fixed(
                PhysicalLocation::reg(test::gprs[1]));
            // The edge joins disjoint ranges with incompatible fixed locations.
            const LiveRangeScan scan{
                {{AllocationType::GPR64Raw,
                  {{1, Def, A::result(InstructionId(0)),
                    LocationRequirement::any_location()},
                   {4, Use, A::edge_argument(BlockEdgeId(0), 0), x0}}},
                 {AllocationType::GPR64Raw,
                  {{9, Def, A::result(InstructionId(1)), x1}}},
                 {AllocationType::GPR64Raw,
                  {{11, Def, A::result(InstructionId(2)), x0}}},
                 {AllocationType::GPR64Tagged,
                  {{13, Def, A::result(InstructionId(3)),
                    LocationRequirement::any_location(
                        RegisterPreference::PreferRegister)}}}},
                {{{LiveRangeId(0), 1}, {LiveRangeId(1), 0}}}};
            return finalize(test::target, scan, pack(scan), frequencies);
        }
    }  // namespace

    TEST(JitAllocationState, EmptyProblem)
    {
        const AllocationState state =
            initial_allocation_state(test::target, {}, -48);
        EXPECT_EQ(-48, state.spill_region.boundary());
        EXPECT_TRUE(state.pending.empty());
        EXPECT_TRUE(state.slices.empty());
        EXPECT_TRUE(state.slice_assignments.empty());
        EXPECT_TRUE(state.bundle_partitions.empty());
    }

    TEST(JitAllocationState, SelectsFixedThenLongestCoverageExcludingGaps)
    {
        using enum AllocationGroup;
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        const SliceId parent = state.owning_slice({BundleId(0), 0});
        const SliceId fixed = state.owning_slice({BundleId(1), 0});
        const SliceId hot = state.owning_slice({BundleId(2), 0});
        EXPECT_EQ((AllocationPriority{Normal, 5}),
                  state.slice(parent).allocation_priority);
        EXPECT_EQ((AllocationPriority{Fixed, 0}),
                  state.slice(fixed).allocation_priority);
        EXPECT_EQ((AllocationPriority{Normal, 1}),
                  state.slice(hot).allocation_priority);
        EXPECT_GT(state.slice(hot).eviction_priority,
                  state.slice(parent).eviction_priority);
        test::check_assignment(test::target, problem, state);
        ASSERT_EQ(3u, state.pending.size());
        EXPECT_EQ(fixed, state.pending.top());
        auto copy = state.pending;
        copy.remove(fixed);
        EXPECT_EQ(parent, copy.top());
        copy.remove(parent);
        EXPECT_EQ(hot, copy.top());

        // An explicit action splits a non-root slice. Its newly isolated
        // fixed definition takes precedence over both normal slices.
        const auto [left, right] =
            split(test::target, problem, state, parent, {2, std::nullopt});
        test::check_assignment(test::target, problem, state);
        ASSERT_EQ(4u, state.pending.size());
        for(SliceId id: {fixed, right, left, hot})
        {
            EXPECT_EQ(id, state.pending.top());
            state.pending.remove(id);
        }
        EXPECT_TRUE(state.pending.empty());
    }

    TEST(JitAllocationState, OnlyDefersSpillableSlicesWithZeroBenefit)
    {
        using A = OccurrenceAnchor;
        using enum OccurrenceKind;
        using enum AllocationGroup;
        constexpr Frequency frequencies[] = {{0, 1}};
        const LiveRangeScan scan{
            {{AllocationType::GPR64Raw,
              {{1, Def, A::result(InstructionId(0)),
                LocationRequirement::any_location()}}},
             {AllocationType::GPR64Raw,
              {{3, Def, A::result(InstructionId(1)),
                LocationRequirement::any_register()}}},
             {AllocationType::GPR64Raw,
              {{5, Def, A::result(InstructionId(2)),
                LocationRequirement::any_location(
                    RegisterPreference::PreferRegister)},
               {2052, Use, A::operand(InstructionId(3), 0),
                LocationRequirement::any_location()}}},
             {AllocationType::GPR64Raw,
              {{7, Def, A::clobber(InstructionId(4), 0),
                LocationRequirement::fixed(
                    PhysicalLocation::reg(test::gprs[0]))}}}},
            {}};
        const PackedProblem problem =
            finalize(test::target, scan, pack(scan), frequencies);
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        test::check_assignment(test::target, problem, state);
        EXPECT_EQ(Deferred, state.slice(SliceId(0)).allocation_priority.group);
        EXPECT_EQ(Normal, state.slice(SliceId(1)).allocation_priority.group);
        EXPECT_EQ(0u, state.slice(SliceId(2)).eviction_priority.weight);
        EXPECT_EQ(Normal, state.slice(SliceId(2)).allocation_priority.group);
        EXPECT_EQ(Fixed, state.slice(SliceId(3)).allocation_priority.group);
        for(SliceId id: {SliceId(3), SliceId(2), SliceId(1), SliceId(0)})
        {
            EXPECT_EQ(id, state.pending.top());
            state.pending.remove(id);
        }
        EXPECT_TRUE(state.pending.empty());
    }

    TEST(JitAllocationState, PendingTiesUseSmallestIdEvenAfterRequeue)
    {
        PendingQueue queue;
        const AllocationPriority allocation_priority{AllocationGroup::Normal,
                                                     4};
        for(SliceId id: {SliceId(2), SliceId(0), SliceId(1)})
            queue.push({id, allocation_priority});
        EXPECT_EQ(SliceId(0), queue.top());
        queue.remove(SliceId(0));
        EXPECT_EQ(SliceId(1), queue.top());
        queue.push({SliceId(0), allocation_priority});
        EXPECT_EQ(SliceId(0), queue.top());
    }

    TEST(JitAllocationState, OccupancyUsesRegisterClassAndNumber)
    {
        using enum RegisterClass;
        AllocationState state(0);
        const PhysicalLocation x0 = PhysicalLocation::reg({GPR, 0});
        const PhysicalLocation d0 = PhysicalLocation::reg({SIMD, 0});
        constexpr uint8_t last = PhysicalRegister::MaxRegistersPerClass - 1;
        const PhysicalLocation high = PhysicalLocation::reg({GPR, last});
        const OccupiedInterval entry{{2, 8}, SliceId(7)};
        auto &table = state.occupancy;
        EXPECT_TRUE(table.lookup(x0).empty());
        table.get_or_create(x0).push_back(entry);
        table.get_or_create(high).push_back({{8, 10}, SliceId(8)});
        EXPECT_TRUE(table.lookup(d0).empty());
        EXPECT_TRUE(table.lookup(PhysicalLocation::reg({GPR, 1})).empty());
        EXPECT_EQ(Occupancy{entry}, table.lookup(x0));
        EXPECT_EQ(SliceId(8), table.lookup(high).at(0).owner);
        // Width is absent from the register key, just as in the materializer.
        EXPECT_EQ(storage(AllocationType::GPR32Raw, x0),
                  storage(AllocationType::GPR64Raw, x0));
    }

    TEST(JitAllocationState, OccupancyUsesStackOffset)
    {
        using enum StackLocationKind;
        OccupancyTable table;
        const PhysicalLocation cell =
            PhysicalLocation::stack({LocalOrTemporary, -8});
        const PhysicalLocation alias =
            PhysicalLocation::stack({OutgoingCallArgument, -8});
        const PhysicalLocation spill =
            PhysicalLocation::stack({SpillSlot, -16});
        const OccupiedInterval entry{{2, 8}, SliceId(7)};
        EXPECT_TRUE(table.lookup(cell).empty());
        table.get_or_create(cell).push_back(entry);
        EXPECT_EQ(Occupancy{entry}, table.lookup(alias));
        EXPECT_TRUE(table.lookup(spill).empty());
        table.get_or_create(spill).push_back({{2, 8}, SliceId(9)});
        EXPECT_EQ(Occupancy{entry}, table.lookup(cell));
        EXPECT_EQ(SliceId(9), table.lookup(spill).at(0).owner);
    }

    TEST(JitAllocationState, OccupiedIntervalsPreserveClippingGapsAndOwners)
    {
        Bundle bundle{};
        bundle.coverage = {{1, 8}, {10, 12}, {12, 21}};
        const SliceCoverage coverage{0, 2, 4, 18};
        const SliceId owner(3);
        Occupancy entries;
        for(IntervalIndex i = coverage.first_interval;
            i <= coverage.last_interval; ++i)
            entries.push_back(occupied_interval(bundle, coverage, i, owner));
        const Occupancy expected{
            {{4, 8}, owner}, {{10, 12}, owner}, {{12, 18}, owner}};
        EXPECT_EQ(expected, entries);
        EXPECT_EQ((OccupiedInterval{{14, 16}, SliceId(4)}),
                  occupied_interval(bundle, {2, 2, 14, 16}, 2, SliceId(4)));
    }

    TEST(JitAllocationState, ZeroBoundaryKeepsSpillsBelowFrameHeader)
    {
        using enum AllocationType;
        const PackedProblem problem = pack_example();
        AllocationState state =
            initial_allocation_state(test::target, problem, 0);
        SpillRegion &region = state.spill_region;
        EXPECT_EQ(0, region.boundary());

        const auto tagged = region.allocate(GPR64Tagged);
        const auto unboxed = region.allocate(SIMD64);
        ASSERT_TRUE(tagged && unboxed);
        const Storage first = storage(GPR64Tagged, *tagged);
        const Storage second = storage(SIMD64, *unboxed);
        EXPECT_EQ(Storage(StackExtent{-8, 8}), first);
        EXPECT_EQ(Storage(StackExtent{-16, 8}), second);
        EXPECT_EQ(-16, region.boundary());

        for(int32_t i = 0; i < FrameHeaderSize; ++i)
        {
            const int64_t slot = FrameHeaderPreviousFpOffset + i;
            const StackExtent header{slot * int64_t(sizeof(Value)),
                                     sizeof(Value)};
            EXPECT_FALSE(interferes(first, header));
            EXPECT_FALSE(interferes(second, header));
        }

        // A later SIMD value can reuse the first eight-byte slot.
        ASSERT_EQ(2u, region.count(SIMD64));
        EXPECT_EQ(first, storage(SIMD64, region.slot(SIMD64, 0)));
        EXPECT_EQ(-16, region.boundary());
    }

    TEST(JitAllocationState, ManagedFrameExtentCountsValueSlotsAndPadding)
    {
        using enum AllocationType;
        detail::AssignedProblem assigned{{}, AllocationState(0)};
        SpillRegion &region = assigned.state.spill_region;
        EXPECT_EQ(0u, assigned.managed_frame_spill_extent());

        const auto first = region.allocate(GPR64Tagged);
        ASSERT_TRUE(first);
        EXPECT_EQ(1u, assigned.managed_frame_spill_extent());
        EXPECT_EQ(*first, region.slot(SIMD64, 0));
        EXPECT_EQ(1u, assigned.managed_frame_spill_extent());

        // Alignment leaves eight bytes between the two spills.
        ASSERT_TRUE(region.allocate(SIMD128));
        EXPECT_EQ(4u, assigned.managed_frame_spill_extent());
        ASSERT_TRUE(region.allocate(SIMD64));
        EXPECT_EQ(5u, assigned.managed_frame_spill_extent());
    }

    TEST(JitAllocationState, ManagedFrameExtentAtLowestByteOffset)
    {
        constexpr int32_t lowest = std::numeric_limits<int32_t>::min();
        detail::AssignedProblem assigned{{}, AllocationState(lowest)};
        EXPECT_EQ(268435456u, assigned.managed_frame_spill_extent());
    }

    TEST(JitAllocationState, FreshSpillsGrowDownwardWithAlignment)
    {
        using enum AllocationType;
        constexpr int32_t initial = -48;
        AllocationState state =
            initial_allocation_state(test::target, {}, initial);
        SpillRegion &region = state.spill_region;
        const auto check = [&](AllocationType type, int32_t expected) {
            const auto location = region.allocate(type);
            ASSERT_TRUE(location);
            ASSERT_TRUE(location->is_stack());
            EXPECT_EQ(StackLocationKind::SpillSlot, location->stack().kind());
            EXPECT_EQ(expected, location->stack().byte_offset());
            EXPECT_EQ(expected, region.boundary());
        };
        check(GPR64Raw, -56);
        check(SIMD128, -80);
        check(GPR64Tagged, -88);
        EXPECT_EQ(40, int64_t(initial) - region.boundary());
        check(SIMD64, -96);
        check(GPR32Raw, -104);
        check(GPR32Raw, -112);
    }

    TEST(JitAllocationState, SpillSlotsAreIndexedByAccessWidth)
    {
        using enum AllocationType;
        SpillRegion region(0);
        const auto first = region.allocate(GPR64Raw);
        const auto narrow = region.allocate(GPR32Raw);
        const auto second = region.allocate(SIMD64);
        const auto wide = region.allocate(SIMD128);
        const auto third = region.allocate(GPR64Tagged);
        ASSERT_TRUE(first && narrow && second && wide && third);
        const int32_t boundary = region.boundary();

        for(AllocationType type: {GPR64Raw, GPR64Tagged, SIMD64})
        {
            ASSERT_EQ(3u, region.count(type));
            EXPECT_TRUE(first->exactly_matches(region.slot(type, 0)));
            EXPECT_TRUE(second->exactly_matches(region.slot(type, 1)));
            EXPECT_TRUE(third->exactly_matches(region.slot(type, 2)));
        }
        // GPR32Raw reserves eight bytes but cannot reuse an eight-byte slot.
        ASSERT_EQ(1u, region.count(GPR32Raw));
        EXPECT_TRUE(narrow->exactly_matches(region.slot(GPR32Raw, 0)));
        ASSERT_EQ(1u, region.count(SIMD128));
        EXPECT_TRUE(wide->exactly_matches(region.slot(SIMD128, 0)));
        EXPECT_EQ(boundary, region.boundary());
    }

    TEST(JitAllocationState, SpillLayoutPreservesLogicalSlotInterference)
    {
        using enum AllocationType;
        constexpr AllocationType types[] = {GPR32Raw, GPR64Raw, GPR64Tagged,
                                            SIMD64, SIMD128};
        struct Slot
        {
            uint8_t width;
            size_t index;
            StackExtent extent;
        };

        const auto check = [&](int32_t initial, AllocationType first,
                               AllocationType second, AllocationType third) {
            SCOPED_TRACE(testing::Message()
                         << initial << " " << int(first) << " " << int(second)
                         << " " << int(third));
            SpillRegion region(initial);
            const StackExtent fixed{initial, 16};
            std::vector<Slot> slots;
            for(AllocationType type: {first, second, third})
            {
                const uint8_t width = byte_width(type);
                const size_t index = region.count(type);
                const auto location = region.allocate(type);
                ASSERT_TRUE(location);
                ASSERT_TRUE(location->is_stack());
                const StackExtent extent =
                    std::get<StackExtent>(storage(type, *location));
                EXPECT_EQ(0, extent.byte_offset % width);
                EXPECT_LE(extent.byte_offset + width, initial);
                EXPECT_FALSE(interferes(extent, fixed));
                slots.push_back({width, index, extent});

                // Re-read every ID through every allocation type of
                // its width.
                for(AllocationType access: types)
                {
                    size_t count = 0;
                    for(const Slot &slot: slots)
                    {
                        if(slot.width != byte_width(access))
                            continue;
                        ASSERT_EQ(count, slot.index);
                        ASSERT_LT(count, region.count(access));
                        const Storage actual =
                            storage(access, region.slot(access, count));
                        EXPECT_EQ(Storage(slot.extent), actual);
                        for(const Slot &other: slots)
                            EXPECT_EQ(slot.width == other.width &&
                                          slot.index == other.index,
                                      interferes(actual, other.extent));
                        ++count;
                    }
                    EXPECT_EQ(count, region.count(access));
                }
            }
        };

        // All alignment residues and ordered triples of access types.
        for(int32_t initial = -15; initial <= 0; ++initial)
            for(AllocationType first: types)
                for(AllocationType second: types)
                    for(AllocationType third: types)
                        check(initial, first, second, third);
    }

    TEST(JitAllocationState, SpillOverflowPreservesBoundaryAndSlots)
    {
        constexpr int32_t lowest = std::numeric_limits<int32_t>::min();
        SpillRegion region(lowest + 15);
        EXPECT_FALSE(region.allocate(AllocationType::SIMD128));
        EXPECT_EQ(0u, region.count(AllocationType::SIMD128));
        EXPECT_EQ(lowest + 15, region.boundary());
        const auto last = region.allocate(AllocationType::GPR64Raw);
        ASSERT_TRUE(last);
        EXPECT_EQ(lowest, last->stack().byte_offset());
        EXPECT_FALSE(region.allocate(AllocationType::GPR64Raw));
        EXPECT_EQ(lowest, region.boundary());
        ASSERT_EQ(1u, region.count(AllocationType::GPR64Raw));
        EXPECT_TRUE(
            last->exactly_matches(region.slot(AllocationType::GPR64Raw, 0)));
    }

    TEST(JitAllocationState, OneUnassignedWholeSlicePerBundle)
    {
        const PackedProblem problem = pack_example();
        const AllocationState state =
            initial_allocation_state(test::target, problem, 0);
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
            initial_allocation_state(test::target, problem, 0);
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
                  conflict.eviction_priority);

        const Slice &fixed = whole(BundleId(1));
        EXPECT_FALSE(fixed.splittable);
        const auto &req = std::get<LocationRequirement>(fixed.requirement);
        EXPECT_EQ(PhysicalLocation::reg(test::gprs[0]), req.fixed_location());
        EXPECT_EQ((EvictionPriority{EvictionRank::UnsplittableFixed, 0}),
                  fixed.eviction_priority);

        const Slice &flexible = whole(BundleId(2));
        EXPECT_FALSE(flexible.splittable);
        EXPECT_TRUE(
            std::get<LocationRequirement>(flexible.requirement).kind() ==
            LocationRequirement::Kind::AnyLocation);
        EXPECT_EQ((EvictionPriority{EvictionRank::Flexible, 10240}),
                  flexible.eviction_priority);
    }

    TEST(JitAllocationState, SummarizesDistinctOwnersAcrossCandidates)
    {
        const PackedProblem problem = pack_example();
        AllocationState state(0);
        const SliceId a = state.add_slice(make_slice(
            test::target, problem, BundleId(0), {0, 1, std::nullopt, 4}));
        const SliceId b =
            state.add_slice(make_slice(test::target, problem, BundleId(1),
                                       {0, 1, std::nullopt, std::nullopt}));
        const SliceId c =
            state.add_slice(make_slice(test::target, problem, BundleId(2),
                                       {0, 1, std::nullopt, std::nullopt}));
        const PhysicalLocation x0 = PhysicalLocation::reg(test::gprs[0]);
        const PhysicalLocation x1 = PhysicalLocation::reg(test::gprs[1]);
        for(SliceId id: {a, b, c})
            state.pending.remove(id);
        state.slice_assignments = {x0, x0, x1};
        state.occupancy.get_or_create(x0) = {{{1, 4}, a}, {{13, 14}, b}};
        state.occupancy.get_or_create(x1) = {{{17, 18}, c}};

        // Both intervals intersect a, including the saved first conflict.
        Bundle bundle{};
        bundle.coverage = {{1, 2}, {3, 18}};
        const SliceCoverage coverage{0, 1, 1, 18};
        auto first = std::get<ConflictProbe>(
            probe(bundle, coverage, state.occupancy, x0));
        const auto second = std::get<ConflictProbe>(
            probe(bundle, coverage, state.occupancy, x1));

        ConflictMarks &marks = state.conflict_marks;
        marks.begin_decision(state.slices.size());
        const ConflictSummary left = state.summarize_conflicts(first);
        EXPECT_EQ(2u, left.count);
        EXPECT_EQ(state.slice(b).eviction_priority,
                  left.maximum_eviction_priority);
        // The first owner is evictable, but the second has fixed eviction rank.
        const EvictionPriority incoming_eviction_priority{
            EvictionRank::UnsplittableFullInstruction, 0};
        EXPECT_TRUE(state.slice(a).eviction_priority <
                    incoming_eviction_priority);
        EXPECT_FALSE(permits_eviction(incoming_eviction_priority, left));
        EXPECT_TRUE(marks.marked(a));
        EXPECT_TRUE(marks.marked(b));
        EXPECT_FALSE(marks.marked(c));
        EXPECT_EQ((OccupiedInterval{{3, 4}, a}), first.remaining.next());

        const ConflictSummary right = state.summarize_conflicts(second);
        EXPECT_EQ(1u, right.count);
        EXPECT_EQ(state.slice(c).eviction_priority,
                  right.maximum_eviction_priority);
        EXPECT_TRUE(marks.marked(a));
        EXPECT_TRUE(marks.marked(b));
        EXPECT_TRUE(marks.marked(c));
    }

    TEST(JitAllocationState, EvictionRequiresStrictlyHigherEvictionPriority)
    {
        using enum EvictionRank;
        const EvictionPriority half{UnsplittableHalfInstruction, 0};
        const EvictionPriority full{UnsplittableFullInstruction, 0};
        EXPECT_TRUE(permits_eviction(full, {2, half}));
        EXPECT_FALSE(permits_eviction(half, {1, full}));
        EXPECT_FALSE(permits_eviction(full, {1, full}));

        const ConflictSummary flexible{1, {Flexible, 10}};
        EXPECT_TRUE(permits_eviction(half, flexible));
        EXPECT_TRUE(permits_eviction({Flexible, 11}, flexible));
        EXPECT_FALSE(permits_eviction({Flexible, 10}, flexible));
        EXPECT_FALSE(permits_eviction({Flexible, 9}, flexible));
    }

    TEST(JitAllocationState, ConflictMarksResetAndGrowBetweenDecisions)
    {
        ConflictMarks marks;
        marks.begin_decision(1);
        EXPECT_TRUE(marks.mark(SliceId(0)));
        EXPECT_FALSE(marks.mark(SliceId(0)));
        marks.begin_decision(2);
        EXPECT_FALSE(marks.marked(SliceId(0)));
        EXPECT_FALSE(marks.marked(SliceId(1)));
        EXPECT_TRUE(marks.mark(SliceId(1)));
    }

    TEST(JitAllocationState, ConflictGenerationWrapClearsStaleMarks)
    {
        ConflictMarks marks;
        marks.begin_decision(2);
        EXPECT_TRUE(marks.mark(SliceId(0)));
        marks.generation = std::numeric_limits<uint32_t>::max();
        EXPECT_TRUE(marks.mark(SliceId(1)));
        marks.begin_decision(2);
        EXPECT_EQ(1u, marks.generation);
        EXPECT_TRUE(marks.mark(SliceId(0)));
        EXPECT_TRUE(marks.mark(SliceId(1)));
    }

    TEST(JitAllocationState, SliceIdsSurviveGrowthOfBothVectors)
    {
        const PackedProblem problem = pack_example();
        AllocationState state(0);
        const BundleId id(0);
        const SliceId first = state.add_slice(
            make_slice(test::target, problem, id, {0, 1, std::nullopt, 2}));
        const PhysicalLocation x0 = PhysicalLocation::reg(test::gprs[0]);
        state.pending.remove(first);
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
