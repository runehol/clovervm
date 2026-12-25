#include "jit/allocation/preferences.h"

#include <cassert>
#include <cstddef>

namespace cl::jit::allocation
{
    void collect_preferences(const PackedProblem &problem,
                             const AllocationState &state, SliceId id,
                             std::span<const Frequency> frequencies,
                             PlacementPreferences &preferences)
    {
        assert(!state.slice_assignment(id));
        preferences.clear();
        const auto add = [&](SliceId other, uint64_t frequency) {
            const auto location = state.slice_assignment(other);
            if(!location)
                return;
            for(PlacementPreference &entry: preferences)
            {
                if(entry.location == *location)
                {
                    entry.benefit += frequency;
                    return;
                }
            }
            preferences.push_back({*location, frequency});
        };

        const Slice &slice = state.slice(id);
        const SliceBounds &bounds = slice.bounds;
        const Bundle &bundle = problem.bundle(slice.bundle);
        for(const IncidentConnection &connection:
            bundle.incident(bounds.begin_idx, bounds.end_idx))
        {
            const BundleOccurrence other = connection.other;
            // Skip both entries of an internal connection without a lookup.
            if(other.bundle == slice.bundle &&
               bounds.begin_idx <= other.index && other.index < bounds.end_idx)
                continue;
            add(state.owning_slice(other), connection.frequency);
        }

        if(!bounds.incoming && !bounds.outgoing)
            return;

        const auto &ids = state.partition(slice.bundle).slices;
        const size_t index = state.partition_index(id);
        assert(index < ids.size() && ids[index] == id);
        if(bounds.incoming)
        {
            // All receivers at this point read from the same source.
            size_t source = index;
            do
            {
                assert(source > 0);
                --source;
            }
            while(state.slice(ids[source]).bounds.incoming == bounds.incoming);
            assert(state.slice(ids[source]).bounds.outgoing == bounds.incoming);
            add(ids[source], frequency_at(frequencies, *bounds.incoming));
        }
        if(bounds.outgoing)
        {
            const uint64_t frequency =
                frequency_at(frequencies, *bounds.outgoing);
            for(size_t i = index + 1; i < ids.size(); ++i)
            {
                if(state.slice(ids[i]).bounds.incoming != bounds.outgoing)
                    break;
                add(ids[i], frequency);
            }
        }
    }
}  // namespace cl::jit::allocation
