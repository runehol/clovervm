#include "jit/allocation/packing.h"

#include "runtime/fatal.h"

#include <cassert>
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

    bool try_merge_ranges(const PackingState &state, PackingBundle &destination,
                          const PackingBundle &source, PackingBundle &scratch)
    {
        assert(&destination != &source && &scratch != &destination &&
               &scratch != &source);
        auto &dst = destination.ranges;
        const auto &src = source.ranges;
        assert(!dst.empty() && !src.empty());
        const auto before = [&](LiveRangeId x, LiveRangeId y) {
            return state.range(x).interval.stop <=
                   state.range(y).interval.start;
        };

        if(before(dst.back(), src.front()))
        {
            dst.insert(dst.end(), src.begin(), src.end());
            return true;
        }
        if(before(src.back(), dst.front()))
        {
            dst.insert(dst.begin(), src.begin(), src.end());
            return true;
        }

        auto &merged = scratch.ranges;
        merged.clear();
        merged.reserve(dst.size() + src.size());
        auto left = dst.cbegin();
        auto right = src.cbegin();
        while(left != dst.cend() && right != src.cend())
        {
            if(before(*left, *right))
                merged.push_back(*left++);
            else if(before(*right, *left))
                merged.push_back(*right++);
            else
                return false;
        }

        // The last comparison already checked the boundary with the suffix.
        if(left != dst.cend())
            merged.insert(merged.end(), left, dst.cend());
        else
            merged.insert(merged.end(), right, src.cend());
        dst.swap(merged);
        return true;
    }

    PackingState pack(const LiveRangeScan &scan)
    {
        PackingState state = promote(scan);
        PackingBundle scratch;
        for(const auto &[source, destination]: scan.connections)
        {
            BundleId keep = state.range(source.range).owner;
            BundleId retire = state.range(destination.range).owner;
            if(keep == retire)
                continue;

            assert(scan.range(source.range).type ==
                   scan.range(destination.range).type);
            if(state.bundle(keep).ranges.size() <
               state.bundle(retire).ranges.size())
                std::swap(keep, retire);

            PackingBundle &smaller = state.bundle(retire);
            if(!try_merge_ranges(state, state.bundle(keep), smaller, scratch))
                continue;

            for(LiveRangeId id: smaller.ranges)
                state.range(id).owner = keep;
            smaller.ranges.clear();
        }
        return state;
    }
}  // namespace cl::jit::allocation
