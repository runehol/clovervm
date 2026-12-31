#include "jit/regalloc/assignment.h"

#include "jit/regalloc/place.h"
#include "jit/regalloc/placement_search.h"
#include "jit/regalloc/split_strategy.h"
#include "object_model/value.h"

#include <cassert>
#include <cstdint>
#include <queue>
#include <utility>
#include <variant>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        struct PendingEntry
        {
            SliceId id;
            AllocationPriority allocation_priority;

            // The smallest ID wins a tie, independently of insertion order.
            friend bool operator<(const PendingEntry &a, const PendingEntry &b)
            {
                if(a.allocation_priority != b.allocation_priority)
                    return a.allocation_priority < b.allocation_priority;
                return a.id > b.id;
            }
        };

        class AssignmentDecision
        {
        public:
            enum class Kind : uint8_t
            {
                Place,
                EvictAndPlace,
                Split,
                FreshSpill,
                Blocked
            };

            static AssignmentDecision place(FreePlacement placement)
            {
                return AssignmentDecision(placement);
            }

            static AssignmentDecision evict_and_place(PhysicalLocation location)
            {
                return AssignmentDecision(location);
            }

            static AssignmentDecision split(Cut cut)
            {
                return AssignmentDecision(cut);
            }

            static AssignmentDecision fresh_spill()
            {
                return AssignmentDecision(Kind::FreshSpill);
            }

            static AssignmentDecision blocked()
            {
                return AssignmentDecision(Kind::Blocked);
            }

            Kind kind() const { return kind_; }

            FreePlacement placement() const
            {
                assert(kind_ == Kind::Place);
                return placement_;
            }

            PhysicalLocation eviction_location() const
            {
                assert(kind_ == Kind::EvictAndPlace);
                return location_;
            }

            Cut cut() const
            {
                assert(kind_ == Kind::Split);
                return cut_;
            }

        private:
            explicit AssignmentDecision(FreePlacement placement)
                : kind_(Kind::Place), placement_(placement)
            {
            }
            explicit AssignmentDecision(PhysicalLocation location)
                : kind_(Kind::EvictAndPlace), location_(location)
            {
            }
            explicit AssignmentDecision(Cut cut) : kind_(Kind::Split), cut_(cut)
            {
            }
            explicit AssignmentDecision(Kind kind) : kind_(kind)
            {
                assert(kind == Kind::FreshSpill || kind == Kind::Blocked);
            }

            Kind kind_;
            union
            {
                Cut cut_;
                FreePlacement placement_;
                PhysicalLocation location_;
            };
        };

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
                return AssignmentDecision::split(
                    constraint_cut(bundle, slice, frequencies));

            if(const auto free = search.find_free_placement(
                   target, problem, state, id, frequencies, rotation))
                return AssignmentDecision::place(*free);
            if(const auto location = search.choose_eviction(state, id))
                return AssignmentDecision::evict_and_place(*location);

            switch(fallback(slice))
            {
                case Fallback::Spill:
                    if(const auto free =
                           search.find_free_spill(problem, state, id))
                        return AssignmentDecision::place(*free);
                    return AssignmentDecision::fresh_spill();
                case Fallback::Split:
                    return AssignmentDecision::split(pressure_cut(
                        bundle, slice, search.conflicts, frequencies));
                case Fallback::Blocked:
                    return AssignmentDecision::blocked();
            }
            __builtin_unreachable();
        }
    }  // namespace

    Result<void, RegisterAllocationError>
    run_strategy(const AllocationTarget &target, const PackedProblem &problem,
                 std::span<const Frequency> frequencies, AllocationState &state)
    {
        using ReturnType = Result<void, RegisterAllocationError>;
        std::vector<PendingEntry> initial;
        initial.reserve(state.bundle_partitions.size());
        for(const BundlePartition &partition: state.bundle_partitions)
            for(SliceId id: partition.slices)
                if(!state.slice_assignment(id))
                    initial.push_back(
                        {id, state.slice(id).allocation_priority});
        std::priority_queue<PendingEntry> pending({}, std::move(initial));
        const auto enqueue = [&](SliceId id) {
            assert(!state.slice_assignment(id));
            pending.push({id, state.slice(id).allocation_priority});
        };

        PlacementSearch search;
        uint64_t rotation = 0;
        while(!pending.empty())
        {
            const SliceId id = pending.top().id;
            pending.pop();
            const AssignmentDecision decision = choose_step(
                target, problem, frequencies, state, id, rotation++, search);
            // No borrowed slice or occupancy iterator survives into mutation.
            search.conflicts.clear();

            using enum AssignmentDecision::Kind;
            switch(decision.kind())
            {
                case Place:
                    place(state, problem, id, decision.placement());
                    break;
                case EvictAndPlace:
                    for(SliceId victim:
                        place(state, problem, id, decision.eviction_location()))
                        enqueue(victim);
                    break;
                case Split:
                    {
                        const auto [left, right] =
                            split(target, problem, state, id, decision.cut());
                        enqueue(left);
                        enqueue(right);
                        break;
                    }
                case FreshSpill:
                    {
                        const AllocationType type =
                            problem.bundle(state.slice(id).bundle).type;
                        const PhysicalLocation fresh =
                            state.spill_region.allocate(type);
                        place(state, problem, id, FreePlacement{fresh, 0});
                        break;
                    }
                case Blocked:
                    return ReturnType::error(
                        RegisterAllocationError::
                            UnsatisfiableRegisterConstraints);
            }
        }
        return ReturnType::ok();
    }

    Result<RegisterAllocationResult, RegisterAllocationError>
    assign(const AllocationTarget &target, const PackedProblem &problem,
           std::span<const Frequency> frequencies, AllocationState &&state)
    {
        using ReturnType =
            Result<RegisterAllocationResult, RegisterAllocationError>;
        CL_TRY(run_strategy(target, problem, frequencies, state));
        return ReturnType::ok(RegisterAllocationResult(std::move(state)));
    }

    Result<RegisterAllocationResult, RegisterAllocationError>
    assign(const AllocationTarget &target, const PackedProblem &problem,
           std::span<const Frequency> frequencies)
    {
        AllocationState state = initial_allocation_state(target, problem, 0);
        return assign(target, problem, frequencies, std::move(state));
    }

    uint32_t RegisterAllocationResult::managed_frame_spill_extent() const
    {
        // Widen before negating because the lowest valid offset is INT32_MIN.
        constexpr int64_t slot_size = sizeof(Value);
        const int64_t bytes = -int64_t(spill_boundary_);
        assert(bytes >= 0 && bytes % slot_size == 0);
        return static_cast<uint32_t>(bytes / slot_size);
    }
}  // namespace cl::jit::regalloc
