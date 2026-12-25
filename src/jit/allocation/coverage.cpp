#include "jit/allocation/coverage.h"

#include <algorithm>
#include <cassert>

namespace cl::jit::allocation
{
    SliceCoverage slice_coverage(const Bundle &bundle,
                                 const SliceBounds &bounds)
    {
        const auto &[begin_idx, end_idx, incoming, outgoing] = bounds;
        const auto &occurrences = bundle.occurrences;
        assert(begin_idx <= end_idx && end_idx <= occurrences.size());
        assert(begin_idx < occurrences.size());
        const Occurrence &first = occurrences[begin_idx];
        assert(incoming.has_value() == (first.kind == OccurrenceKind::Use));
        const IntervalIndex first_interval =
            bundle.interval_by_occurrence[begin_idx];
        if(begin_idx == end_idx)
        {
            // The next use belongs to the value carried between the two points.
            assert(incoming && outgoing && *incoming < *outgoing);
            return {first_interval, first_interval, *incoming, *outgoing};
        }

        const Position start = incoming.value_or(first.position);
        const Position minimum_stop =
            occurrences[end_idx - 1].minimum_coverage().stop;
        return {first_interval, bundle.interval_by_occurrence[end_idx - 1],
                start, std::max(minimum_stop, outgoing.value_or(0))};
    }
}  // namespace cl::jit::allocation
