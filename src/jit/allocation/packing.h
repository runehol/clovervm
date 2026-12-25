#ifndef CL_JIT_ALLOCATION_PACKING_H
#define CL_JIT_ALLOCATION_PACKING_H

#include "jit/allocation/problem.h"
#include "util/dense_id.h"

#include <absl/container/inlined_vector.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cl::jit::allocation
{
    struct PackingBundle;
    using PackingBundleId = DenseId<PackingBundle>;

    struct PackingRange
    {
        Interval interval;
        PackingBundleId owner;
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

        PackingBundle &bundle(PackingBundleId id)
        {
            return bundles[id.value()];
        }
        const PackingBundle &bundle(PackingBundleId id) const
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

    struct Bundle
    {
        AllocationType type;
        std::vector<Occurrence> occurrences;
        // One interval per definition, even when adjacent intervals touch.
        std::vector<Interval> coverage;
        // Total unoccupied length before each interval, starting at zero.
        std::vector<Position> gaps;
        std::vector<uint32_t> interval_by_occurrence;
    };

    using BundleId = DenseId<Bundle>;

    struct BundleOccurrence
    {
        BundleId bundle;
        size_t index;

        friend bool operator==(BundleOccurrence, BundleOccurrence) = default;
    };

    struct BundleConnection
    {
        BundleOccurrence source;
        BundleOccurrence destination;
    };

    // Assignment and publication share this immutable, owning representation.
    struct PackedProblem
    {
        std::vector<Bundle> bundles;
        std::vector<BundleConnection> connections;

        const Bundle &bundle(BundleId id) const { return bundles[id.value()]; }
        const Occurrence &occurrence(BundleOccurrence ref) const
        {
            return bundle(ref.bundle).occurrences[ref.index];
        }
    };

    // Requires the packing state for this scan. Final IDs skip retired slots.
    PackedProblem finalize(const LiveRangeScan &scan,
                           const PackingState &state);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PACKING_H
