#include "jit/allocation/publication.h"

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/packing.h"

#include <cassert>
#include <cstddef>

namespace cl::jit::allocation::detail
{
    OccurrenceAssignments publish_occurrences(const PackedProblem &problem,
                                              const AllocationState &state)
    {
        assert(state.pending.empty());
        size_t count = 0;
        for(const Bundle &bundle: problem.bundles)
            count += bundle.occurrences.size();

        OccurrenceAssignments assignments;
        assignments.reserve(count);
        // The partition excludes retired slices. Empty slices carry transfers
        // but own no occurrence anchors.
        for(const BundlePartition &partition: state.bundle_partitions)
            for(SliceId id: partition.slices)
            {
                const Slice &slice = state.slice(id);
                const auto &occurrences =
                    problem.bundle(slice.bundle).occurrences;
                const auto location = state.slice_assignment(id);
                assert(location);
                for(OccurrenceIndex i = slice.bounds.begin_idx;
                    i < slice.bounds.end_idx; ++i)
                    assignments.emplace(occurrences[i].anchor, *location);
            }
        assert(assignments.size() == count);
        return assignments;
    }
}  // namespace cl::jit::allocation::detail
