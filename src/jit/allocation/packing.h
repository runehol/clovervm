#ifndef CL_JIT_ALLOCATION_PACKING_H
#define CL_JIT_ALLOCATION_PACKING_H

#include "jit/allocation/frequency.h"
#include "jit/allocation/problem.h"
#include "jit/allocation/slice_bounds.h"
#include "util/dense_id.h"

#include <absl/container/inlined_vector.h>
#include <cstdint>
#include <span>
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

    // Strategy step before pack(). Differential fixtures supply their own
    // order.
    void order_connections_for_packing(LiveRangeScan &scan);

    // Process a well-formed scan in supplied connection order. Retired
    // bundles keep their slots so surviving bundle IDs remain stable.
    PackingState pack(const LiveRangeScan &scan);

    struct Bundle;
    using BundleId = DenseId<Bundle>;

    struct BundleOccurrence
    {
        BundleId bundle;
        OccurrenceIndex index;

        friend bool operator==(BundleOccurrence, BundleOccurrence) = default;
    };

    struct IncidentConnection
    {
        BundleOccurrence other;
        uint64_t frequency;
    };

    using ConnectionOffset = uint32_t;

    struct Bundle
    {
        AllocationType type;
        std::vector<Occurrence> occurrences;
        // One interval per definition, even when adjacent intervals touch.
        std::vector<Interval> coverage;
        // Total unoccupied length before each interval, starting at zero.
        std::vector<Position> gaps;
        std::vector<IntervalIndex> interval_by_occurrence;
        // Entry k sums the marked occurrences strictly before k.
        std::vector<RegisterBenefit> prefix_benefit;
        // First later requirement that changes this one, or occurrences.size().
        std::vector<OccurrenceIndex> next_change;

        // One row per occurrence and a final end offset. A slice spans
        // consecutive rows, including both entries of any internal connection.
        std::vector<ConnectionOffset> connection_offsets;
        std::vector<IncidentConnection> connections;

        std::span<const IncidentConnection> incident(OccurrenceIndex begin,
                                                     OccurrenceIndex end) const
        {
            const ConnectionOffset start = connection_offsets[begin];
            return std::span(connections)
                .subspan(start, connection_offsets[end] - start);
        }
    };

    inline RegisterBenefit register_benefit(const Bundle &bundle,
                                            const SliceBounds &bounds)
    {
        return bundle.prefix_benefit[bounds.end_idx] -
               bundle.prefix_benefit[bounds.begin_idx];
    }

    // Assignment and publication share this immutable, owning representation.
    struct PackedProblem
    {
        std::vector<Bundle> bundles;

        const Bundle &bundle(BundleId id) const { return bundles[id.value()]; }
        const Occurrence &occurrence(BundleOccurrence ref) const
        {
            return bundle(ref.bundle).occurrences[ref.index];
        }
    };

    // Requires the packing state for this scan. Final IDs skip retired slots.
    // Frequencies start at zero, with increasing starts and counts in 1..10^9.
    PackedProblem finalize(const AllocationTarget &target,
                           const LiveRangeScan &scan, const PackingState &state,
                           std::span<const Frequency> frequencies);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PACKING_H
