#include "jit/allocation/place.h"

#include <cassert>
#include <cstddef>

namespace cl::jit::allocation
{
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
        {
            Occupancy &merged = state.occupancy_scratch;
            assert(merged.empty());
            merged.reserve(entries.size() +
                           (coverage.last_interval - coverage.first_interval) +
                           1);
            auto existing = entries.begin() + index;
            merged.insert(merged.end(), entries.begin(), existing);
            for(IntervalIndex i = coverage.first_interval;
                i <= coverage.last_interval; ++i)
            {
                const OccupiedInterval entry =
                    occupied_interval(bundle, coverage, i, id);
                while(existing != entries.end() &&
                      existing->interval.stop <= entry.interval.start)
                    merged.push_back(*existing++);
                assert(existing == entries.end() ||
                       entry.interval.stop <= existing->interval.start);
                merged.push_back(entry);
            }
            merged.insert(merged.end(), existing, entries.end());
            entries.swap(merged);
            merged.clear();
        }
        state.pending.remove(id);
        state.slice_assignments[id.value()] = placement.location;
    }
}  // namespace cl::jit::allocation
