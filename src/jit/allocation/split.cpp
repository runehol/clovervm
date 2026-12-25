#include "jit/allocation/split.h"

#include <cassert>

namespace cl::jit::allocation
{
    std::optional<Cut> find_cut(const Bundle &bundle, const SliceBounds &bounds)
    {
        const auto &[begin, end, incoming, outgoing] = bounds;
        assert(begin <= end && end <= bundle.occurrences.size());
        if(begin == end)
        {
            assert(incoming && outgoing && *incoming < *outgoing);
            if(*outgoing - *incoming > 2)
                return Cut{begin, *incoming + 2};
            return std::nullopt;
        }

        if(begin + 1 < end)
        {
            const OccurrenceIndex k = begin + 1;
            const Occurrence &second = bundle.occurrences[k];
            if(second.kind == OccurrenceKind::Def)
                return Cut{k, std::nullopt};
            return Cut{k, early(second.position)};
        }

        const Occurrence &only = bundle.occurrences[begin];
        const Position point = only.kind == OccurrenceKind::Use
                                   ? early(only.position)
                                   : next(only.position);
        // A definition has no incoming point. For a use, prefer the left cut.
        if(incoming && *incoming < point)
            return Cut{begin, point};
        if(outgoing && point < *outgoing)
            return Cut{end, point};
        return std::nullopt;
    }
}  // namespace cl::jit::allocation
