#include "jit_allocation_reference.h"

#include "jit/regalloc/split.h"
#include "jit/transfer_storage.h"

#include <absl/container/flat_hash_map.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>

namespace cl::jit::regalloc::test
{
    std::vector<Interval> reference_coverage(const Bundle &bundle,
                                             const SliceBounds &bounds)
    {
        const auto &[begin, end, incoming, outgoing] = bounds;
        std::vector<Interval> expected;
        if(incoming)
            expected.push_back({*incoming, *incoming});
        for(OccurrenceIndex i = begin; i < end; ++i)
        {
            const Occurrence &o = bundle.occurrences[i];
            if(o.kind == OccurrenceKind::Def)
                expected.push_back(o.minimum_coverage());
            else
            {
                if(expected.empty())
                {
                    ADD_FAILURE() << "use without an interval origin";
                    return {};
                }
                expected.back().stop = o.minimum_coverage().stop;
            }
        }
        if(expected.empty())
        {
            ADD_FAILURE() << "slice without an interval origin";
            return {};
        }
        if(outgoing)
            expected.back().stop = std::max(expected.back().stop, *outgoing);

        return expected;
    }

    namespace
    {
        AllocationPriority
        reference_allocation_priority(const Bundle &bundle,
                                      const SliceBounds &bounds,
                                      const std::vector<Interval> &intervals)
        {
            // All execution frequencies are positive, so a single marked
            // occurrence rules out deferral, even when eviction weight rounds
            // to zero.
            bool defer = true;
            for(OccurrenceIndex i = bounds.begin_idx; i < bounds.end_idx; ++i)
            {
                const Occurrence &o = bundle.occurrences[i];
                if(o.requirement.kind() ==
                       LocationRequirement::Kind::FixedLocation &&
                   !find_cut(bundle, bounds))
                    return {AllocationGroup::Fixed, 0};
                if(o.requirement.benefits_from_register() ||
                   o.requirement.kind() !=
                       LocationRequirement::Kind::AnyLocation)
                    defer = false;
            }
            if(defer)
                return {AllocationGroup::Deferred, 0};

            Position length = 0;
            for(Interval interval: intervals)
                length += interval.stop - interval.start;
            return {AllocationGroup::Normal, length};
        }

        void check_pending(PendingQueue actual,
                           std::vector<PendingEntry> &expected)
        {
            std::ranges::sort(
                expected, [](const PendingEntry &a, const PendingEntry &b) {
                    const auto &x = a.allocation_priority;
                    const auto &y = b.allocation_priority;
                    if(x.group != y.group)
                        return x.group == AllocationGroup::Fixed ||
                               y.group == AllocationGroup::Deferred;
                    if(x.coverage != y.coverage)
                        return x.coverage > y.coverage;
                    return a.id < b.id;
                });
            ASSERT_EQ(expected.size(), actual.size());
            for(const PendingEntry &entry: expected)
            {
                ASSERT_EQ(entry.id, actual.top());
                actual.remove(actual.top());
            }
            EXPECT_TRUE(actual.empty());
        }

        // Read each requirement independently of the cached slice summary.
        void check_location(const AllocationTarget &target,
                            const Bundle &bundle, const SliceBounds &bounds,
                            const SpillRegion &spills,
                            PhysicalLocation location)
        {
            const auto &pool =
                target.register_class(register_class(bundle.type))
                    .allocation_order();
            const bool allocatable =
                location.is_register() &&
                std::ranges::find(pool, location.reg()) != pool.end();
            bool pinned = false;
            for(OccurrenceIndex i = bounds.begin_idx; i < bounds.end_idx; ++i)
            {
                SCOPED_TRACE(i);
                const auto &requirement = bundle.occurrences[i].requirement;
                if(const auto *fixed = requirement.fixed_location_if())
                {
                    EXPECT_TRUE(location.aliases(*fixed));
                    EXPECT_TRUE(target.valid_fixed(bundle.type, location));
                    pinned = true;
                }
                else if(requirement.kind() ==
                        LocationRequirement::Kind::AnyRegister)
                    EXPECT_TRUE(allocatable);
            }
            // Even an empty slice needs a pool register or a matching spill
            // slot.
            if(pinned || allocatable)
                return;
            for(size_t i = 0; i < spills.count(bundle.type); ++i)
                if(location.exactly_matches(spills.slot(bundle.type, i)))
                    return;
            ADD_FAILURE() << "Expected an allocatable register or a spill slot "
                             "of the slice's size";
        }

        void check_parallel_transfer(const ParallelTransfer &phase)
        {
            ASSERT_FALSE(phase.empty());
            for(size_t i = 0; i < phase.size(); ++i)
            {
                SCOPED_TRACE(i);
                const Transfer &transfer = phase[i];
                const Storage destination =
                    storage(transfer.type, transfer.destination);
                EXPECT_NE(storage(transfer.type, transfer.source), destination);
                for(size_t j = 0; j < i; ++j)
                {
                    const Transfer &other = phase[j];
                    EXPECT_FALSE(interferes(
                        destination, storage(other.type, other.destination)))
                        << "conflicts with destination " << j;
                }
            }
        }
    }  // namespace

    PublishedRegisterAllocation publish_and_check(const PackedProblem &problem,
                                                  const AllocationState &state)
    {
        PublishedRegisterAllocation result = publish(problem, state);
        for(const auto &[position, phase]: result.transfers.splits)
        {
            SCOPED_TRACE(testing::Message() << "split at " << position);
            check_parallel_transfer(phase);
        }
        for(const auto &[edge, phase]: result.transfers.edges)
        {
            SCOPED_TRACE(testing::Message() << "edge " << edge.value());
            check_parallel_transfer(phase);
        }
        return result;
    }

    void check_assignment(const AllocationTarget &target,
                          const PackedProblem &problem,
                          const AllocationState &state)
    {
        ASSERT_EQ(problem.bundles.size(), state.bundle_partitions.size());
        ASSERT_EQ(state.slices.size(), state.slice_assignments.size());
        std::vector<bool> active(state.slices.size());
        std::vector<PendingEntry> pending;
        absl::flat_hash_map<PhysicalLocation, Occupancy> expected;
        // Check empty locations too, including cells left behind by eviction.
        for(RegisterClass cls: {RegisterClass::GPR, RegisterClass::SIMD})
            for(uint8_t n = 0; n < PhysicalRegister::MaxRegistersPerClass; ++n)
                expected.try_emplace(PhysicalLocation::reg({cls, n}));
        for(AllocationType type:
            {AllocationType::GPR32Raw, AllocationType::GPR64Raw,
             AllocationType::SIMD128})
            for(size_t i = 0; i < state.spill_region.count(type); ++i)
                expected.try_emplace(state.spill_region.slot(type, i));

        for(size_t i = 0; i < problem.bundles.size(); ++i)
        {
            const Bundle &bundle = problem.bundles[i];
            for(const Occurrence &o: bundle.occurrences)
                if(const auto *fixed = o.requirement.fixed_location_if())
                    expected.try_emplace(*fixed);
            // Mirror ValidPartition, including the order across slice
            // boundaries.
            const auto &ids = state.bundle_partitions[i].slices;
            ASSERT_FALSE(ids.empty());
            OccurrenceIndex next_index = 0;
            Position previous = 0;
            for(size_t j = 0; j < ids.size(); ++j)
            {
                const SliceId id = ids[j];
                SCOPED_TRACE(id.value());
                ASSERT_LT(id.value(), active.size());
                ASSERT_FALSE(active[id.value()]);
                active[id.value()] = true;
                const Slice &slice = state.slice(id);
                ASSERT_EQ(i, slice.bundle.value());
                const SliceBounds &bounds = slice.bounds;
                ASSERT_EQ(next_index, bounds.begin_idx);
                ASSERT_LE(next_index, bounds.end_idx);
                next_index = bounds.end_idx;
                ASSERT_LE(next_index, bundle.occurrences.size());

                // Only the slice before a run of receivers supplies the value.
                std::optional<Position> successor;
                if(j + 1 < ids.size())
                {
                    ASSERT_LT(ids[j + 1].value(), state.slices.size());
                    successor = state.slice(ids[j + 1]).bounds.incoming;
                }
                const auto outgoing =
                    bounds.incoming == successor ? std::nullopt : successor;
                ASSERT_EQ(outgoing, bounds.outgoing)
                    << "inconsistent cached outgoing point";
                if(bounds.begin_idx == bounds.end_idx)
                    ASSERT_TRUE(bounds.incoming && outgoing);
                else
                    ASSERT_EQ(bounds.incoming.has_value(),
                              bundle.occurrences[bounds.begin_idx].kind ==
                                  OccurrenceKind::Use);

                if(bounds.incoming)
                {
                    ASSERT_NE(j, 0u);
                    ASSERT_EQ(*bounds.incoming % 2, 0u) << "odd incoming point";
                    ASSERT_LE(previous, *bounds.incoming)
                        << "incoming point precedes prior occurrence or "
                           "transfer";
                    previous = *bounds.incoming;
                }
                for(OccurrenceIndex k = bounds.begin_idx; k < bounds.end_idx;
                    ++k)
                {
                    const Occurrence &o = bundle.occurrences[k];
                    const Position position = o.kind == OccurrenceKind::Use
                                                  ? early(o.position)
                                                  : next(o.position);
                    ASSERT_LE(previous, position)
                        << "out-of-order occurrence " << k;
                    previous = position;
                }
                const auto intervals = reference_coverage(bundle, bounds);
                const auto allocation_priority = reference_allocation_priority(
                    bundle, slice.bounds, intervals);
                EXPECT_EQ(allocation_priority, slice.allocation_priority);
                const auto location = state.slice_assignment(id);
                if(!location)
                {
                    pending.push_back({id, allocation_priority});
                    continue;
                }
                check_location(target, bundle, slice.bounds, state.spill_region,
                               *location);
                auto it = expected.find(*location);
                ASSERT_NE(it, expected.end());
                for(Interval interval: intervals)
                    it->second.push_back({interval, id});
            }
            ASSERT_EQ(next_index, bundle.occurrences.size());
        }
        for(size_t i = 0; i < active.size(); ++i)
            if(!active[i])
                EXPECT_FALSE(state.slice_assignments[i]);

        for(auto &[location, entries]: expected)
        {
            std::ranges::sort(entries, {}, [](const OccupiedInterval &e) {
                return e.interval.start;
            });
            Position stop = 0;
            for(const auto &entry: entries)
            {
                EXPECT_LE(stop, entry.interval.start);
                EXPECT_LT(entry.interval.start, entry.interval.stop);
                stop = entry.interval.stop;
            }
            EXPECT_EQ(entries, state.occupancy.lookup(location));
        }
        check_pending(state.pending, pending);
    }
}  // namespace cl::jit::regalloc::test
