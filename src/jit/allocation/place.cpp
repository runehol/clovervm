#include "jit/allocation/place.h"

#include <cassert>
#include <cstddef>

namespace cl::jit::allocation
{
    namespace
    {
        enum class MergeMode
        {
            Free,
            Evict
        };

        template <MergeMode mode>
        void merge_occupancy(AllocationState &state, const Bundle &bundle,
                             SliceId id, Occupancy &entries, size_t index)
        {
            const Slice &incoming = state.slice(id);
            const SliceCoverage &coverage = incoming.coverage;
            Occupancy &merged = state.occupancy_scratch;
            assert(merged.empty());
            assert(mode == MergeMode::Free || index == 0);
            merged.reserve(entries.size() +
                           (coverage.last_interval - coverage.first_interval) +
                           1);
            auto existing = entries.begin() + index;
            merged.insert(merged.end(), entries.begin(), existing);
            IntervalIndex i = coverage.first_interval;
            for(; existing != entries.end(); ++existing)
            {
                if constexpr(mode == MergeMode::Evict)
                {
                    const SliceId owner = existing->owner;
                    if(state.conflict_marks.marked(owner))
                    {
                        // Keep the mark to drop later intervals of this victim.
                        auto &assignment =
                            state.slice_assignments[owner.value()];
                        if(assignment)
                        {
                            assert(state.slice(owner).eviction_priority <
                                   incoming.eviction_priority);
                            assignment.reset();
                            state.enqueue(owner);
                        }
                        continue;
                    }
                }
                while(i <= coverage.last_interval)
                {
                    const OccupiedInterval entry =
                        occupied_interval(bundle, coverage, i, id);
                    if(entry.interval.start >= existing->interval.stop)
                        break;
                    assert(entry.interval.stop <= existing->interval.start);
                    merged.push_back(entry);
                    ++i;
                }
                merged.push_back(*existing);
            }
            for(; i <= coverage.last_interval; ++i)
                merged.push_back(occupied_interval(bundle, coverage, i, id));
            entries.swap(merged);
            merged.clear();
        }
    }  // namespace

    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               FreePlacement placement)
    {
        assert(!state.slice_assignment(id));
        const Slice &slice = state.slice(id);
        const Bundle &bundle = problem.bundle(slice.bundle);
        const SliceCoverage &coverage = slice.coverage;
        Occupancy &entries = state.occupancy.get_or_create(placement.location);
        const size_t index = placement.insertion_index;
        assert(index <= entries.size());
        if(coverage.first_interval == coverage.last_interval)
        {
            const OccupiedInterval entry = occupied_interval(
                bundle, coverage, coverage.first_interval, id);
            assert(index == 0 ||
                   entries[index - 1].interval.stop <= entry.interval.start);
            assert(index == entries.size() ||
                   entry.interval.stop <= entries[index].interval.start);
            if(index == entries.size())
                entries.push_back(entry);
            else
                entries.insert(entries.begin() + index, entry);
        }
        else
            merge_occupancy<MergeMode::Free>(state, bundle, id, entries, index);
        state.pending.remove(id);
        state.slice_assignments[id.value()] = placement.location;
    }

    void place(AllocationState &state, const PackedProblem &problem, SliceId id,
               PhysicalLocation location)
    {
        assert(!state.slice_assignment(id));
        assert(!location.is_stack() ||
               location.stack().kind() != StackLocationKind::SpillSlot);
        const Bundle &bundle = problem.bundle(state.slice(id).bundle);
        Occupancy &entries = state.occupancy.get_or_create(location);
        // A requeued victim may outrank the incoming slice in the pending heap.
        state.pending.remove(id);
        // A victim can own intervals before and after the incoming coverage.
        merge_occupancy<MergeMode::Evict>(state, bundle, id, entries, 0);
        state.slice_assignments[id.value()] = location;
    }
}  // namespace cl::jit::allocation
