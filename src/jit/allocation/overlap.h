#ifndef CL_JIT_ALLOCATION_OVERLAP_H
#define CL_JIT_ALLOCATION_OVERLAP_H

#include "jit/allocation/occupancy.h"

#include <algorithm>
#include <cassert>
#include <optional>
#include <span>

namespace cl::jit::allocation
{
    // All three inputs must remain alive and unchanged throughout the probe.
    // Copies resume independently. Discard them before Place or Split.
    class OverlapIterator
    {
    public:
        OverlapIterator(const Bundle &bundle, const SliceCoverage &coverage,
                        const Occupancy &occupancy)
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
                if(remaining_.front().interval.stop <= a.start)
                {
                    // On entry or after a gap, skip all occupants ending
                    // before or exactly at the next covered position.
                    const auto first = std::ranges::upper_bound(
                        remaining_, a.start, {}, [](const OccupiedInterval &e) {
                            return e.interval.stop;
                        });
                    remaining_ = {first, remaining_.end()};
                    if(remaining_.empty())
                        break;
                }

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
        OccupiedInterval first;
        OverlapIterator remaining;
    };

    // Probe occupancy only. The caller selects eligible locations and keeps
    // the inputs stable until all saved probes have been discarded.
    [[nodiscard]] inline std::optional<ConflictProbe>
    probe(const Bundle &bundle, const SliceCoverage &coverage,
          const OccupancyTable &occupancy, PhysicalLocation location)
    {
        OverlapIterator it(bundle, coverage, occupancy.lookup(location));
        const auto first = it.next();
        if(!first)
            return std::nullopt;
        return ConflictProbe{location, *first, it};
    }
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_OVERLAP_H
