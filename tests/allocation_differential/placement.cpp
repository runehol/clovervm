#include "placement.h"

#include "jit/allocation/place.h"

#include <utility>

namespace cl::jit::allocation::differential
{
    namespace
    {
        bool try_existing(const PackedProblem &problem, AllocationState &state,
                          SliceId id, PhysicalLocation location)
        {
            const Slice &slice = state.slice(id);
            {
                const ProbeResult result =
                    probe(problem.bundle(slice.bundle), slice.coverage,
                          state.occupancy, location);
                if(const auto *free = std::get_if<FreePlacement>(&result))
                {
                    place(state, problem, id, *free);
                    return true;
                }
                state.conflict_marks.begin_decision(state.slices.size());
                const ConflictSummary summary =
                    state.summarize_conflicts(std::get<ConflictProbe>(result));
                if(!permits_eviction(slice.eviction_priority, summary))
                    return false;
            }
            // Discard the borrowed overlap iterator before mutating occupancy.
            place(state, problem, id, location);
            return true;
        }
    }  // namespace

    std::optional<PhysicalLocation>
    fixed_location(AllocationType type, const PlacementRequest &request)
    {
        if(const auto *reg = std::get_if<PhysicalRegister>(&request))
            return PhysicalLocation::reg(*reg);
        const auto *cell = std::get_if<StackExtent>(&request);
        if(!cell || cell->byte_width != byte_width(type) ||
           !std::in_range<int32_t>(cell->byte_offset))
            return std::nullopt;
        // Fixtures identify fixed cells by extent and carry no ABI role.
        return PhysicalLocation::stack(
            {StackLocationKind::LocalOrTemporary,
             static_cast<int32_t>(cell->byte_offset)});
    }

    bool try_place(const AllocationTarget &target, const PackedProblem &problem,
                   AllocationState &state, BundleId bundle, uint64_t index,
                   PlacementRequest request)
    {
        if(bundle.value() >= state.bundle_partitions.size())
            return false;
        const auto &ids = state.partition(bundle).slices;
        if(index >= ids.size())
            return false;
        const SliceId id = ids[index];
        if(state.slice_assignment(id))
            return false;

        const AllocationType type = problem.bundle(bundle).type;
        const RequirementSummary &summary = state.slice(id).requirement;
        if(!std::holds_alternative<SpillRequest>(request))
        {
            const auto location = fixed_location(type, request);
            return location && accepts(target, type, summary, *location) &&
                   try_existing(problem, state, id, *location);
        }

        const auto [size, slot] = std::get<SpillRequest>(request);
        const auto *req = std::get_if<LocationRequirement>(&summary);
        if(size != byte_width(type) || !req ||
           req->kind() != LocationRequirement::Kind::AnyLocation)
            return false;
        SpillRegion &region = state.spill_region;
        if(slot < region.count(type))
            return try_existing(problem, state, id, region.slot(type, slot));
        if(slot != region.count(type))
            return false;

        // The next slot is free by construction. Grow the frame only on
        // success.
        const auto fresh = region.allocate(type);
        if(!fresh)
            return false;
        place(state, problem, id, FreePlacement{*fresh, 0});
        return true;
    }
}  // namespace cl::jit::allocation::differential
