#include "jit/allocation/assignment.h"

#include "jit/allocation/place.h"
#include "jit/allocation/placement_search.h"
#include "jit/allocation/split_strategy.h"

#include <cassert>
#include <variant>

namespace cl::jit::allocation
{
    namespace
    {
        struct EvictAndPlace
        {
            PhysicalLocation location;
        };
        struct FreshSpill
        {
        };
        struct Blocked
        {
        };
        using AssignmentDecision = std::variant<FreePlacement, EvictAndPlace,
                                                FreshSpill, Cut, Blocked>;

        // Selection only updates scratch storage and conflict marks.
        AssignmentDecision choose_step(const AllocationTarget &target,
                                       const PackedProblem &problem,
                                       std::span<const Frequency> frequencies,
                                       AllocationState &state, SliceId id,
                                       uint64_t rotation,
                                       PlacementSearch &search)
        {
            const Slice &slice = state.slice(id);
            const Bundle &bundle = problem.bundle(slice.bundle);
            if(std::holds_alternative<Incompatible>(slice.requirement))
                return constraint_cut(bundle, slice, frequencies);

            if(const auto free = search.find_free_placement(
                   target, problem, state, id, frequencies, rotation))
                return *free;
            if(const auto location = search.choose_eviction(state, id))
                return EvictAndPlace{*location};

            switch(fallback(slice))
            {
                case Fallback::Spill:
                    if(const auto free =
                           search.find_free_spill(problem, state, id))
                        return *free;
                    return FreshSpill{};
                case Fallback::Split:
                    return pressure_cut(bundle, slice, search.conflicts,
                                        frequencies);
                case Fallback::Blocked:
                    return Blocked{};
            }
            __builtin_unreachable();
        }
    }  // namespace

    AssignmentStatus assign(const AllocationTarget &target,
                            const PackedProblem &problem,
                            std::span<const Frequency> frequencies,
                            AllocationState &state)
    {
        PlacementSearch search;
        uint64_t rotation = 0;
        while(!state.pending.empty())
        {
            const SliceId id = state.pending.top();
            const AssignmentDecision decision = choose_step(
                target, problem, frequencies, state, id, rotation++, search);
            // No borrowed slice or occupancy iterator survives into mutation.
            search.conflicts.clear();

            if(const auto *free = std::get_if<FreePlacement>(&decision))
                place(state, problem, id, *free);
            else if(const auto *evict = std::get_if<EvictAndPlace>(&decision))
                place(state, problem, id, evict->location);
            else if(const auto *cut = std::get_if<Cut>(&decision))
                split(target, problem, state, id, *cut);
            else if(std::holds_alternative<FreshSpill>(decision))
            {
                const AllocationType type =
                    problem.bundle(state.slice(id).bundle).type;
                const auto fresh = state.spill_region.allocate(type);
                if(!fresh)
                    return AssignmentStatus::FrameOverflow;
                place(state, problem, id, FreePlacement{*fresh, 0});
            }
            else
            {
                assert(std::holds_alternative<Blocked>(decision));
                return AssignmentStatus::Blocked;
            }
        }
        return AssignmentStatus::Complete;
    }
}  // namespace cl::jit::allocation
