#ifndef CL_JIT_ALLOCATION_OVERLAP_H
#define CL_JIT_ALLOCATION_OVERLAP_H

#include "jit/allocation/occupancy.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <optional>
#include <span>
#include <variant>

namespace cl::jit::allocation
{
    // Disjoint intervals have increasing stops. Keep the first interval
    // that could overlap start, even if it starts before that position.
    inline std::span<const OccupiedInterval>
    skip_before(std::span<const OccupiedInterval> entries, Position start)
    {
        if(entries.empty() || entries.front().interval.stop > start)
            return entries;
        const auto first = std::ranges::upper_bound(
            entries, start, {},
            [](const OccupiedInterval &e) { return e.interval.stop; });
        return {first, entries.end()};
    }

    // All three inputs must remain alive and unchanged throughout the probe.
    // Copies resume independently. Discard them before Place or Split.
    class OverlapIterator
    {
    public:
        OverlapIterator(const Bundle &bundle, const SliceCoverage &coverage,
                        std::span<const OccupiedInterval> occupancy)
            : bundle_(&bundle), coverage_(&coverage),
              interval_(coverage.first_interval), remaining_(occupancy)
        {
            assert(interval_ <= coverage.last_interval);
            assert(coverage.last_interval < bundle.coverage.size());
        }

        // One result per intersection. An owner may appear more than once.
        std::optional<OccupiedInterval> next()
        {
            while(!remaining_.empty())
            {
                const Interval a = coverage_->interval(*bundle_, interval_);
                remaining_ = skip_before(remaining_, a.start);
                if(remaining_.empty())
                    break;

                const auto &[b, owner] = remaining_.front();
                if(b.stop <= a.stop)
                    remaining_ = remaining_.subspan(1);
                if(a.stop <= b.stop)
                {
                    if(interval_ == coverage_->last_interval)
                        remaining_ = {};
                    else
                        ++interval_;
                }
                if(b.start < a.stop)
                    return OccupiedInterval{
                        {std::max(a.start, b.start), std::min(a.stop, b.stop)},
                        owner};
            }
            return std::nullopt;
        }

    private:
        const Bundle *bundle_;
        const SliceCoverage *coverage_;
        IntervalIndex interval_;
        std::span<const OccupiedInterval> remaining_;
    };

    struct ConflictProbe
    {
        PhysicalLocation location;
        // Initially the first intersection. Availability search advances it.
        OccupiedInterval current;
        OverlapIterator remaining;
    };

    struct FreePlacement
    {
        PhysicalLocation location;
        // Index for the first interval, before probing any later gaps.
        size_t insertion_index;
    };

    using ProbeResult = std::variant<FreePlacement, ConflictProbe>;

    // Probe occupancy only. The caller selects eligible locations and keeps
    // the inputs stable until all saved probes have been discarded.
    [[nodiscard]] inline ProbeResult probe(const Bundle &bundle,
                                           const SliceCoverage &coverage,
                                           const OccupancyTable &occupancy,
                                           PhysicalLocation location)
    {
        const Occupancy &entries = occupancy.lookup(location);
        const auto suffix = skip_before(entries, coverage.start);
        OverlapIterator it(bundle, coverage, suffix);
        const auto first = it.next();
        if(!first)
            return FreePlacement{location, entries.size() - suffix.size()};
        return ConflictProbe{location, *first, it};
    }
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_OVERLAP_H
