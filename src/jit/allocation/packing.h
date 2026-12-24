#ifndef CL_JIT_ALLOCATION_PACKING_H
#define CL_JIT_ALLOCATION_PACKING_H

#include "jit/allocation/problem.h"
#include "util/dense_id.h"

#include <absl/container/inlined_vector.h>
#include <vector>

namespace cl::jit::allocation
{
    struct PackingBundle;
    using BundleId = DenseId<PackingBundle>;

    struct PackingRange
    {
        Interval interval;
        BundleId owner;
    };

    struct PackingBundle
    {
        absl::InlinedVector<LiveRangeId, 1> ranges;
    };

    struct PackingState
    {
        std::vector<PackingRange> ranges;
        std::vector<PackingBundle> bundles;

        PackingRange &range(LiveRangeId id) { return ranges[id.value()]; }
        const PackingRange &range(LiveRangeId id) const
        {
            return ranges[id.value()];
        }

        PackingBundle &bundle(BundleId id) { return bundles[id.value()]; }
        const PackingBundle &bundle(BundleId id) const
        {
            return bundles[id.value()];
        }
    };

    // Requires a well-formed scan. The scan retains all occurrences.
    PackingState promote(const LiveRangeScan &scan);

    // Inputs are distinct, nonempty and internally ordered without overlap.
    // On success only destination takes the merged IDs. The caller uses the
    // intact source to update owners. Scratch must be separate from both.
    [[nodiscard]] bool try_merge_ranges(const PackingState &state,
                                        PackingBundle &destination,
                                        const PackingBundle &source,
                                        PackingBundle &scratch);

    // Process a well-formed scan in supplied connection order. Retired
    // bundles keep their slots so surviving bundle IDs remain stable.
    PackingState pack(const LiveRangeScan &scan);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PACKING_H
