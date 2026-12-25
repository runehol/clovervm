#include "jit/allocation/split_strategy.h"

#include <algorithm>
#include <cassert>

namespace cl::jit::allocation
{
    std::optional<Cut>
    longest_free_prefix(const Bundle &bundle, const Slice &slice,
                        std::span<const ConflictProbe> conflicts)
    {
        const SliceBounds &bounds = slice.bounds;
        assert(bounds.begin_idx < bounds.end_idx);

        // Every prefix that fits another register also fits the register
        // whose first conflict starts latest.
        Position limit = slice.coverage.start;
        for(const ConflictProbe &probe: conflicts)
            if(probe.location.is_register())
                limit = std::max(limit, probe.first.interval.start);
        if(limit == slice.coverage.start)
            return std::nullopt;

        // A retained use still occupies its full minimum interval even
        // when the transfer happens earlier.
        const auto begin = bundle.occurrences.begin();
        const auto end = begin + bounds.end_idx;
        const auto right = std::ranges::upper_bound(
            begin + bounds.begin_idx, end, limit, {},
            [](const Occurrence &o) { return o.minimum_coverage().stop; });
        const auto index = static_cast<OccurrenceIndex>(right - begin);
        if(index == bounds.begin_idx &&
           (!bounds.incoming || early(limit) <= *bounds.incoming))
            return std::nullopt;
        if(right != end && right->kind == OccurrenceKind::Def)
            return cut_before(bundle, index);

        // The first excluded use ends after limit, so its Early point
        // allows this transfer. If all occurrences fit, only an outgoing
        // continuation can account for the conflict.
        const Cut cut{index, early(limit)};
        assert(legal_cut(bundle, bounds, cut));
        return cut;
    }
}  // namespace cl::jit::allocation
