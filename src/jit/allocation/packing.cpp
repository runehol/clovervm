#include "jit/allocation/packing.h"

#include "runtime/fatal.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit::allocation
{
    PackingState promote(const LiveRangeScan &scan)
    {
        const size_t count = scan.live_ranges.size();
        if(count != 0 && !std::in_range<uint32_t>(count - 1))
            fatal("JIT live range ID overflow");

        PackingState state;
        state.ranges.reserve(count);
        state.bundles.reserve(count);
        for(size_t i = 0; i < count; ++i)
        {
            const LiveRangeId id(static_cast<uint32_t>(i));
            state.ranges.push_back(
                {scan.range(id).interval(), BundleId(id.value())});
            state.bundles.emplace_back().ranges.push_back(id);
        }
        return state;
    }
}  // namespace cl::jit::allocation
