#include "jit/allocation/packing.h"

#include "jit/allocation/requirements.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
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
                {scan.range(id).interval(), PackingBundleId(id.value())});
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

    void order_connections_for_packing(LiveRangeScan &scan)
    {
        std::ranges::stable_sort(scan.connections, std::ranges::greater{},
                                 &Connection::frequency);
    }

    PackingState pack(const LiveRangeScan &scan)
    {
        PackingState state = promote(scan);
        PackingBundle scratch;
        for(const Connection &connection: scan.connections)
        {
            const auto &source = connection.source;
            const auto &destination = connection.destination;
            PackingBundleId keep = state.range(source.range).owner;
            PackingBundleId retire = state.range(destination.range).owner;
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

    namespace
    {
        void index_connections(PackedProblem &packed, const LiveRangeScan &scan,
                               std::span<const BundleOccurrence> starts)
        {
            const auto translate = [&](LiveRangeOccurrence ref) {
                const BundleOccurrence start = starts[ref.range.value()];
                return BundleOccurrence{start.bundle, start.index + ref.index};
            };
            const auto count = [&](LiveRangeOccurrence ref) {
                const auto [id, index] = translate(ref);
                auto &degree =
                    packed.bundles[id.value()].connection_offsets[index];
                if(degree == std::numeric_limits<ConnectionOffset>::max())
                    fatal("JIT occurrence connection count overflow");
                ++degree;
            };
            for(const Connection &connection: scan.connections)
            {
                count(connection.source);
                count(connection.destination);
            }

            // Prefix sums give row ends. The extra zero count leaves the
            // final offset equal to the total number of entries.
            for(Bundle &bundle: packed.bundles)
            {
                uint64_t total = 0;
                for(ConnectionOffset &offset: bundle.connection_offsets)
                {
                    total += offset;
                    if(!std::in_range<ConnectionOffset>(total))
                        fatal("JIT bundle connection count overflow");
                    offset = static_cast<ConnectionOffset>(total);
                }
                bundle.connections.resize(total, {{BundleId(0), 0}, 0});
            }

            // Fill backwards to preserve scan order within each row. Each
            // row end becomes its start, without a separate cursor array.
            const auto insert = [&](BundleOccurrence here,
                                    BundleOccurrence other,
                                    uint64_t frequency) {
                Bundle &bundle = packed.bundles[here.bundle.value()];
                const ConnectionOffset offset =
                    --bundle.connection_offsets[here.index];
                bundle.connections[offset] = {other, frequency};
            };
            for(const Connection &connection:
                std::views::reverse(scan.connections))
            {
                const BundleOccurrence from = translate(connection.source);
                const BundleOccurrence to = translate(connection.destination);
                insert(from, to, connection.frequency);
                insert(to, from, connection.frequency);
            }
        }
    }  // namespace

    PackedProblem finalize(const AllocationTarget &target,
                           const LiveRangeScan &scan, const PackingState &state,
                           std::span<const Frequency> frequencies)
    {
        assert(!frequencies.empty() && frequencies.front().start == 0);
        PackedProblem result;
        // Packing partitions the ranges, so each entry is set exactly once
        // before any connection is translated.
        std::vector<BundleOccurrence> starts(scan.live_ranges.size(),
                                             {BundleId(0), 0});
        for(const PackingBundle &group: state.bundles)
        {
            if(group.ranges.empty())
                continue;

            const BundleId id(static_cast<uint32_t>(result.bundles.size()));
            Bundle bundle{};
            bundle.type = scan.range(group.ranges.front()).type;
            size_t count = 0;
            for(LiveRangeId range: group.ranges)
                count += scan.range(range).occurrences.size();
            // A 32-bit count times the maximum frequency fits in
            // RegisterBenefit.
            if(!std::in_range<OccurrenceIndex>(count))
                fatal("JIT bundle occurrence count overflow");
            bundle.occurrences.reserve(count);
            bundle.connection_offsets.resize(count + 1);
            bundle.coverage.reserve(group.ranges.size());
            bundle.gaps.reserve(group.ranges.size());
            bundle.interval_by_occurrence.reserve(count);
            bundle.prefix_benefit.reserve(count + 1);
            bundle.prefix_benefit.push_back(0);
            auto next_frequency = frequencies.begin() + 1;
            uint64_t frequency = frequencies.front().frequency;
            Position gaps = 0;
            for(LiveRangeId range: group.ranges)
            {
                const auto &occurrences = scan.range(range).occurrences;
                // Both indices fit in the checked occurrence count above.
                starts[range.value()] = {id, static_cast<OccurrenceIndex>(
                                                 bundle.occurrences.size())};
                const auto index =
                    static_cast<IntervalIndex>(bundle.coverage.size());
                const Interval interval = state.range(range).interval;
                if(!bundle.coverage.empty())
                {
                    assert(bundle.coverage.back().stop <= interval.start);
                    gaps += interval.start - bundle.coverage.back().stop;
                }
                bundle.gaps.push_back(gaps);
                bundle.coverage.push_back(interval);
                bundle.interval_by_occurrence.insert(
                    bundle.interval_by_occurrence.end(), occurrences.size(),
                    index);
                for(const Occurrence &o: occurrences)
                {
                    bundle.occurrences.push_back(o);
                    RegisterBenefit benefit = bundle.prefix_benefit.back();
                    if(o.requirement.benefits_from_register())
                    {
                        // Positions increase within a bundle. Skip any
                        // intervening blocks without walking the gap.
                        if(next_frequency != frequencies.end() &&
                           o.position >= next_frequency->start)
                        {
                            next_frequency = std::ranges::upper_bound(
                                next_frequency, frequencies.end(), o.position,
                                {}, &Frequency::start);
                            frequency = (next_frequency - 1)->frequency;
                        }
                        benefit += frequency;
                    }
                    bundle.prefix_benefit.push_back(benefit);
                }
            }
            bundle.next_change = build_next_change(target, bundle.occurrences);
            result.bundles.push_back(std::move(bundle));
        }

        index_connections(result, scan, starts);
        return result;
    }
}  // namespace cl::jit::allocation
