#ifndef CL_JIT_ALLOCATION_PACKING_H
#define CL_JIT_ALLOCATION_PACKING_H

#include "jit/allocation/problem.h"
#include "util/dense_id.h"

#include <absl/container/inlined_vector.h>
#include <vector>

namespace cl::jit::allocation
{
    using LiveRangeId = DenseId<LiveRange>;

    struct PackingBundle
    {
        absl::InlinedVector<LiveRangeId, 1> ranges;
    };

    struct PackingState
    {
        // Indexed by LiveRangeId in scan order, independent of bundle order.
        std::vector<Interval> intervals;
        std::vector<PackingBundle> bundles;
    };

    // Requires a well-formed scan. The scan retains all occurrences.
    PackingState promote(const LiveRangeScan &scan);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PACKING_H
