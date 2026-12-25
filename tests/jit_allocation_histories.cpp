#include "jit_allocation_reference.h"

#include "jit/allocation/place.h"
#include "jit/allocation/split.h"
#include "jit/transfer_storage.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <set>
#include <variant>
#include <vector>

namespace cl::jit::allocation::test
{
    namespace
    {
        struct FreshSlot
        {
        };
        using Action =
            std::variant<Cut, FreePlacement, PhysicalLocation, FreshSlot>;

        // Reconstruct all intersections from the assignment alone. Preserve
        // repeated owners until after comparing the iterator's entire output.
        void check_probe(const PackedProblem &problem, AllocationState &state,
                         const Slice &slice, PhysicalLocation location,
                         std::set<SliceId> &marked,
                         std::vector<Action> &actions)
        {
            const Bundle &bundle = problem.bundle(slice.bundle);
            const auto incoming = reference_coverage(bundle, slice.bounds);
            const Storage candidate = storage(bundle.type, location);
            Occupancy expected;
            size_t insertion = 0;
            for(const BundlePartition &partition: state.bundle_partitions)
                for(SliceId id: partition.slices)
                {
                    const auto assigned = state.slice_assignment(id);
                    if(!assigned)
                        continue;
                    const Slice &other = state.slice(id);
                    const Bundle &owner = problem.bundle(other.bundle);
                    if(!interferes(candidate, storage(owner.type, *assigned)))
                        continue;
                    for(Interval a: reference_coverage(owner, other.bounds))
                    {
                        if(a.stop <= incoming.front().start)
                            ++insertion;
                        for(Interval b: incoming)
                        {
                            const Interval overlap{std::max(a.start, b.start),
                                                   std::min(a.stop, b.stop)};
                            if(overlap.start < overlap.stop)
                                expected.push_back({overlap, id});
                        }
                    }
                }
            const ProbeResult result =
                probe(bundle, slice.coverage, state.occupancy, location);
            if(expected.empty())
            {
                const auto *free = std::get_if<FreePlacement>(&result);
                ASSERT_NE(nullptr, free);
                ASSERT_EQ(location, free->location);
                ASSERT_EQ(insertion, free->insertion_index);
                actions.push_back(*free);
                return;
            }

            std::ranges::sort(expected, {}, [](const OccupiedInterval &e) {
                return e.interval.start;
            });
            const auto *conflict = std::get_if<ConflictProbe>(&result);
            ASSERT_NE(nullptr, conflict);
            ASSERT_EQ(location, conflict->location);
            ASSERT_EQ(expected.front(), conflict->current);
            OverlapIterator it = conflict->remaining;
            for(size_t i = 1; i < expected.size(); ++i)
                ASSERT_EQ(expected[i], it.next());
            ASSERT_FALSE(it.next());

            const size_t before = marked.size();
            EvictionPriority maximum{};
            bool allowed =
                !location.is_stack() ||
                location.stack().kind() != StackLocationKind::SpillSlot;
            for(const OccupiedInterval &hit: expected)
            {
                marked.insert(hit.owner);
                const EvictionPriority victim =
                    state.slice(hit.owner).eviction_priority;
                maximum = std::max(maximum, victim);
                allowed &= victim < slice.eviction_priority;
            }
            const ConflictSummary summary =
                state.summarize_conflicts(*conflict);
            ASSERT_EQ(marked.size() - before, summary.count);
            ASSERT_EQ(maximum, summary.maximum_eviction_priority);
            ASSERT_EQ(allowed, permits_eviction(
                                   location, slice.eviction_priority, summary));
            if(allowed)
                actions.push_back(location);
        }

        void collect_actions(const AllocationTarget &target,
                             const PackedProblem &problem,
                             AllocationState &state, SliceId id,
                             std::vector<Action> &actions)
        {
            const Slice &slice = state.slice(id);
            const Bundle &bundle = problem.bundle(slice.bundle);
            const SliceBounds &bounds = slice.bounds;
            for(OccurrenceIndex k = bounds.begin_idx; k <= bounds.end_idx; ++k)
            {
                if(legal_cut(bundle, bounds, {k, std::nullopt}))
                    actions.emplace_back(Cut{k, std::nullopt});
                for(Position p = 0; p <= bundle.coverage.back().stop; p += 2)
                    if(legal_cut(bundle, bounds, {k, p}))
                        actions.emplace_back(Cut{k, p});
            }
            ASSERT_EQ(slice.splittable, !actions.empty());

            const auto *req =
                std::get_if<LocationRequirement>(&slice.requirement);
            if(!req)
                return;
            std::vector<PhysicalLocation> candidates;
            if(const auto *fixed = std::get_if<FixedLocation>(req))
                candidates.push_back(fixed->location);
            else
            {
                const auto &regs =
                    target.register_class(register_class(bundle.type));
                for(PhysicalRegister reg: regs.allocation_order())
                    candidates.push_back(PhysicalLocation::reg(reg));
                if(std::holds_alternative<AnyLocation>(*req))
                {
                    for(size_t i = 0; i < state.spill_region.count(bundle.type);
                        ++i)
                        candidates.push_back(
                            state.spill_region.slot(bundle.type, i));
                    actions.emplace_back(FreshSlot{});
                }
            }

            // Each assigned slice occupies just one candidate location.
            state.conflict_marks.begin_decision(state.slices.size());
            std::set<SliceId> marked;
            for(PhysicalLocation location: candidates)
            {
                ASSERT_TRUE(
                    accepts(target, bundle.type, slice.requirement, location));
                ASSERT_NO_FATAL_FAILURE(check_probe(problem, state, slice,
                                                    location, marked, actions));
            }
            for(size_t i = 0; i < state.slices.size(); ++i)
                ASSERT_EQ(marked.contains(SliceId(i)),
                          state.conflict_marks.marked(SliceId(i)));
        }
    }  // namespace

    void check_histories(const AllocationTarget &target,
                         const PackedProblem &problem, int32_t spill_boundary)
    {
        for(uint32_t seed = 0; seed < 64; ++seed)
        {
            SCOPED_TRACE(seed);
            std::mt19937 rng(seed);
            AllocationState state =
                initial_allocation_state(target, problem, spill_boundary);
            ASSERT_NO_FATAL_FAILURE(check_assignment(target, problem, state));
            for(size_t step = 0; !state.pending.empty(); ++step)
            {
                SCOPED_TRACE(step);
                ASSERT_LT(step, 512u);
                std::vector<SliceId> pending;
                for(const BundlePartition &partition: state.bundle_partitions)
                    for(SliceId id: partition.slices)
                        if(!state.slice_assignment(id))
                            pending.push_back(id);
                ASSERT_FALSE(pending.empty());
                const SliceId id = pending[rng() % pending.size()];
                SCOPED_TRACE(id.value());
                std::vector<Action> actions;
                ASSERT_NO_FATAL_FAILURE(
                    collect_actions(target, problem, state, id, actions));
                ASSERT_FALSE(actions.empty());
                const Action &action = actions[rng() % actions.size()];
                if(const auto *cut = std::get_if<Cut>(&action))
                    split(target, problem, state, id, *cut);
                else if(const auto *free = std::get_if<FreePlacement>(&action))
                    place(state, problem, id, *free);
                else if(const auto *eviction =
                            std::get_if<PhysicalLocation>(&action))
                    place(state, problem, id, *eviction);
                else
                {
                    const auto fresh = state.spill_region.allocate(
                        problem.bundle(state.slice(id).bundle).type);
                    ASSERT_TRUE(fresh);
                    place(state, problem, id, FreePlacement{*fresh, 0});
                }
                ASSERT_NO_FATAL_FAILURE(
                    check_assignment(target, problem, state));
            }
        }
    }
}  // namespace cl::jit::allocation::test
