#include "jit/allocation/placement_search.h"

#include <cassert>
#include <cstddef>
#include <utility>
#include <variant>

namespace cl::jit::allocation
{
    std::optional<FreePlacement> PlacementSearch::find_free_placement(
        const AllocationTarget &target, const PackedProblem &problem,
        const AllocationState &state, SliceId id,
        std::span<const Frequency> frequencies, uint64_t rotation_counter)
    {
        assert(!state.slice_assignment(id));
        conflicts.clear();
        const Slice &slice = state.slice(id);
        const auto *requirement =
            std::get_if<LocationRequirement>(&slice.requirement);
        if(!requirement)
            return std::nullopt;

        const Bundle &bundle = problem.bundle(slice.bundle);
        const AllocationGroup group = slice.allocation_priority.group;
        auto try_location =
            [&](PhysicalLocation location) -> std::optional<FreePlacement> {
            const ProbeResult result =
                probe(bundle, slice.coverage, state.occupancy, location);
            if(const auto *free = std::get_if<FreePlacement>(&result))
            {
                conflicts.clear();
                return *free;
            }
            if(group != AllocationGroup::Deferred)
                conflicts.push_back(std::get<ConflictProbe>(result));
            return std::nullopt;
        };

        // A splittable slice can also require a single fixed location.
        if(const auto *fixed = std::get_if<FixedLocation>(requirement))
            return try_location(fixed->location);

        collect_preferences(problem, state, id, frequencies, preferences);
        order.build(target.register_class(register_class(bundle.type)),
                    state.occupancy, preferences, rotation_counter, group,
                    bundle.type, state.spill_region);
        while(const auto location = order.next(state.spill_region))
            if(const auto free = try_location(*location))
                return free;
        return std::nullopt;
    }

    std::optional<PhysicalLocation>
    PlacementSearch::choose_eviction(AllocationState &state, SliceId id)
    {
        assert(!state.slice_assignment(id));
        if(conflicts.empty())
            return std::nullopt;

        const EvictionPriority incoming = state.slice(id).eviction_priority;
        std::optional<PhysicalLocation> winner;
        std::pair<EvictionPriority, size_t> best{};
        // Each owner occupies one location. Marks from other candidates
        // cannot affect the winning location's filtered merge.
        state.conflict_marks.begin_decision(state.slices.size());
        for(const ConflictProbe &probe: conflicts)
        {
            const ConflictSummary summary = state.summarize_conflicts(probe);
            if(!permits_eviction(probe.location, incoming, summary))
                continue;
            const std::pair cost{summary.maximum_eviction_priority,
                                 summary.count};
            // Keep the first candidate in probe order on an exact tie.
            if(!winner || cost < best)
            {
                winner = probe.location;
                best = cost;
            }
        }
        if(winner)
            conflicts.clear();
        return winner;
    }

    Fallback fallback(const Slice &slice)
    {
        // Deferred uses unscaled benefit. A positive benefit may round to
        // zero eviction weight and still justify splitting.
        if(slice.allocation_priority.group == AllocationGroup::Deferred)
            return Fallback::Spill;
        if(slice.splittable)
            return Fallback::Split;
        const auto *req = std::get_if<LocationRequirement>(&slice.requirement);
        if(req && std::holds_alternative<AnyLocation>(*req))
            return Fallback::Spill;
        return Fallback::Blocked;
    }

    std::optional<FreePlacement>
    PlacementSearch::choose_spill(const PackedProblem &problem,
                                  AllocationState &state, SliceId id)
    {
        const Slice &slice = state.slice(id);
        assert(!state.slice_assignment(id));
        assert(fallback(slice) == Fallback::Spill);
        conflicts.clear();
        const Bundle &bundle = problem.bundle(slice.bundle);
        // Deferred slices already exhausted the mixed order.
        if(slice.allocation_priority.group != AllocationGroup::Deferred)
        {
            SpillProbeOrder slots(preferences, bundle.type, state.spill_region);
            while(const auto location = slots.next())
            {
                const ProbeResult result =
                    probe(bundle, slice.coverage, state.occupancy, *location);
                if(const auto *free = std::get_if<FreePlacement>(&result))
                    return *free;
            }
        }
        const auto fresh = state.spill_region.allocate(bundle.type);
        if(!fresh)
            return std::nullopt;
        return FreePlacement{*fresh, 0};
    }
}  // namespace cl::jit::allocation
