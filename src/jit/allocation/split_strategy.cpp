#include "jit/allocation/split_strategy.h"

#include <algorithm>
#include <cassert>
#include <variant>

namespace cl::jit::allocation
{
    LoopCutCursor::LoopCutCursor(const Bundle &bundle,
                                 const SliceBounds &bounds, const Cut &baseline,
                                 std::span<const Frequency> frequencies,
                                 Direction direction)
        : bundle_(bundle), frequencies_(frequencies), direction_(direction),
          begin_(direction == Direction::Earlier ? bounds.begin_idx
                                                 : baseline.index),
          end_(direction == Direction::Earlier ? baseline.index
                                               : bounds.end_idx)
    {
        assert(legal_cut(bundle, bounds, baseline));
        assert(!frequencies.empty() && frequencies.front().start == 0);
        if(end_ - begin_ < 2)
            return;

        // A baseline between independent values can straddle two frequencies.
        const auto adjacent =
            direction == Direction::Earlier ? end_ - 1 : begin_;
        const Position start = bundle.occurrences[adjacent].position;
        const auto after =
            std::ranges::upper_bound(frequencies, start, {}, &Frequency::start);
        interval_ = static_cast<size_t>(after - frequencies.begin() - 1);
        coldest_ = frequencies[interval_].frequency;
    }

    std::optional<Cut> LoopCutCursor::next()
    {
        const auto &occurrences = bundle_.occurrences;
        while(coldest_ > 1 && end_ - begin_ >= 2)
        {
            Position boundary;
            if(direction_ == Direction::Earlier)
            {
                if(interval_ == 0)
                    break;
                boundary = frequencies_[interval_].start;
                if(boundary <= occurrences[begin_].position)
                    break;
                --interval_;
            }
            else
            {
                if(interval_ + 1 == frequencies_.size())
                    break;
                boundary = frequencies_[interval_ + 1].start;
                if(boundary > occurrences[end_ - 1].position)
                    break;
                ++interval_;
            }

            const uint64_t frequency = frequencies_[interval_].frequency;
            if(frequency >= coldest_)
                continue;
            coldest_ = frequency;

            // Shrinking the search range excludes previous cuts even when
            // several colder boundaries fall in the same coverage gap.
            const auto first = occurrences.begin();
            const auto right =
                std::ranges::lower_bound(first + begin_, first + end_, boundary,
                                         {}, &Occurrence::position);
            const auto index = static_cast<OccurrenceIndex>(right - first);
            if(index == begin_ || index == end_ ||
               right->kind != OccurrenceKind::Def)
                continue;
            if(direction_ == Direction::Earlier)
                end_ = index;
            else
                begin_ = index;
            return cut_before(bundle_, index);
        }
        return std::nullopt;
    }

    uint64_t cut_cost(const Bundle &bundle, const Slice &slice, const Cut &cut,
                      std::span<const Frequency> frequencies)
    {
        assert(legal_cut(bundle, slice.bounds, cut));
        uint64_t cost =
            cut.transfer ? frequency_at(frequencies, *cut.transfer) : 0;
        const OccurrenceIndex begin = slice.bounds.begin_idx;
        const OccurrenceIndex end = slice.bounds.end_idx;
        const OccurrenceIndex k = cut.index;
        const bool scan_left = k - begin <= end - k;
        const auto entries =
            scan_left ? bundle.incident(begin, k) : bundle.incident(k, end);
        const OccurrenceIndex other_begin = scan_left ? k : begin;
        const OccurrenceIndex other_end = scan_left ? end : k;

        // Each crossing has exactly one endpoint in the smaller child.
        // Exclude connections separated by packing or an earlier cut.
        for(const IncidentConnection &entry: entries)
        {
            const BundleOccurrence other = entry.other;
            if(other.bundle == slice.bundle && other_begin <= other.index &&
               other.index < other_end)
                cost += entry.frequency;
        }
        return cost;
    }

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
                limit = std::max(limit, probe.current.interval.start);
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

    std::optional<Cut> CutCursor::advance_to(Position p)
    {
        const auto &[begin, end, incoming, outgoing] = bounds_;
        const auto &occurrences = bundle_.occurrences;
        const auto latest_start = [](const Occurrence &o) {
            return o.minimum_coverage().start;
        };

        // A leading cut needs room strictly after the incoming point.
        // Empty slices share this lower bound with the trailing cut.
        if(index_ == begin && index_ < end &&
           (!incoming || *incoming >= latest_start(occurrences[index_])))
            ++index_;

        // Stay at the same index while a later transfer there is possible.
        // Try its immediate successor before searching across a larger jump.
        if(index_ < end && latest_start(occurrences[index_]) < p)
        {
            ++index_;
            if(index_ < end && latest_start(occurrences[index_]) < p)
            {
                const auto first = occurrences.begin();
                const auto it = std::ranges::lower_bound(
                    first + index_ + 1, first + end, p, {}, latest_start);
                index_ = static_cast<OccurrenceIndex>(it - first);
            }
        }

        if(index_ < end && occurrences[index_].kind == OccurrenceKind::Def)
            return cut_before(bundle_, index_);
        if(index_ == end && (!outgoing || p >= *outgoing))
            return std::nullopt;

        // p is bounded by an even use position or a strict outgoing bound,
        // so rounding up cannot overflow. Definitions above may start Late.
        const Position lower = index_ == begin
                                   ? next(*incoming)
                                   : occurrences[index_ - 1].order_position();
        const Position transfer = std::max(lower, early(p + 1));
        if(index_ == end && transfer >= *outgoing)
            return std::nullopt;
        const Cut cut{index_, transfer};
        assert(legal_cut(bundle_, bounds_, cut));
        return cut;
    }

    namespace
    {
        // Queries advance in position order. With no register candidates
        // the whole remaining slice is unavailable.
        std::optional<Position>
        occupied_until(Position start, Position stop,
                       std::span<ConflictProbe> conflicts)
        {
            Position earliest_end = stop;
            for(ConflictProbe &probe: conflicts)
            {
                if(!probe.location.is_register())
                    continue;
                // A new occupant may start exactly where the last one ended.
                while(probe.current.interval.stop <= start)
                {
                    const auto hit = probe.remaining.next();
                    if(!hit)
                        return std::nullopt;
                    probe.current = *hit;
                }
                if(probe.current.interval.start > start)
                    return std::nullopt;
                earliest_end =
                    std::min(earliest_end, probe.current.interval.stop);
            }

            return earliest_end;
        }
    }  // namespace

    std::optional<Cut> earliest_available(const Bundle &bundle,
                                          const Slice &slice,
                                          std::span<ConflictProbe> conflicts)
    {
        CutCursor cursor(bundle, slice.bounds);
        Position from = slice.coverage.start;
        while(const auto cut = cursor.advance_to(from))
        {
            const Position start =
                cut->transfer ? *cut->transfer
                              : bundle.occurrences[cut->index].position;
            const auto end =
                occupied_until(start, slice.coverage.stop, conflicts);
            if(!end)
                return cut;
            if(*end == slice.coverage.stop)
                break;
            assert(*end > start);
            from = *end;
        }
        return std::nullopt;
    }

    namespace
    {
        enum class Refinement
        {
            Prefix,
            Availability,
            Bisection
        };

        Cut refine(const Bundle &bundle, const Slice &slice, Cut baseline,
                   std::span<const Frequency> frequencies, Refinement mode,
                   std::span<ConflictProbe> conflicts = {})
        {
            if(frequencies.size() == 1)
                return baseline;

            const SliceBounds &bounds = slice.bounds;
            const auto smaller_child = [&](Cut cut) {
                return std::min(cut.index - bounds.begin_idx,
                                bounds.end_idx - cut.index);
            };
            Cut best = baseline;
            std::optional<uint64_t> best_cost;
            const auto visit = [&](Direction direction) {
                LoopCutCursor cursor(bundle, bounds, baseline, frequencies,
                                     direction);
                while(const auto candidate = cursor.next())
                {
                    // Earlier prefixes already fit. Later exits must have a
                    // register free at the independent definition's start.
                    if(mode == Refinement::Availability &&
                       occupied_until(
                           bundle.occurrences[candidate->index].position,
                           slice.coverage.stop, conflicts))
                        continue;

                    if(!best_cost)
                        best_cost =
                            cut_cost(bundle, slice, baseline, frequencies);
                    const uint64_t cost =
                        cut_cost(bundle, slice, *candidate, frequencies);
                    // Each direction visits nearest first. Only bisection
                    // compares candidates from opposite directions on a tie.
                    if(cost < *best_cost ||
                       (cost == *best_cost && mode == Refinement::Bisection &&
                        smaller_child(*candidate) > smaller_child(best)))
                    {
                        best = *candidate;
                        best_cost = cost;
                    }
                }
            };
            if(mode != Refinement::Availability)
                visit(Direction::Earlier);
            if(mode != Refinement::Prefix)
                visit(Direction::Later);
            return best;
        }

        Cut trim_singleton(const Bundle &bundle, const Slice &slice)
        {
            const SliceBounds &bounds = slice.bounds;
            const SingletonTrims trims = singleton_trims(bundle, bounds);
            assert(trims.left || trims.right);
            // A Late use may shed its continuation without reducing coverage.
            if(!trims.left)
                return {bounds.end_idx, trims.point};
            if(trims.right)
            {
                const Interval minimum =
                    bundle.occurrences[bounds.begin_idx].minimum_coverage();
                const Position left = minimum.start - slice.coverage.start;
                const Position right = slice.coverage.stop - minimum.stop;
                if(right > left)
                    return {bounds.end_idx, trims.point};
            }
            return {bounds.begin_idx, trims.point};
        }
    }  // namespace

    Cut constraint_cut(const Bundle &bundle, const Slice &slice,
                       std::span<const Frequency> frequencies)
    {
        const auto &conflict = std::get<Incompatible>(slice.requirement);
        assert(slice.bounds.begin_idx < conflict.index &&
               conflict.index < slice.bounds.end_idx);
        return refine(bundle, slice, cut_before(bundle, conflict.index),
                      frequencies, Refinement::Prefix);
    }

    Cut pressure_cut(const Bundle &bundle, const Slice &slice,
                     std::span<ConflictProbe> conflicts,
                     std::span<const Frequency> frequencies)
    {
        const auto &bounds = slice.bounds;
        assert(slice.splittable && bounds.begin_idx < bounds.end_idx);
        assert(std::holds_alternative<LocationRequirement>(slice.requirement));
        if(!conflicts.empty())
        {
            if(const auto prefix =
                   longest_free_prefix(bundle, slice, conflicts))
                return refine(bundle, slice, *prefix, frequencies,
                              Refinement::Prefix);
            if(const auto available =
                   earliest_available(bundle, slice, conflicts))
                return refine(bundle, slice, *available, frequencies,
                              Refinement::Availability, conflicts);
        }
        const OccurrenceIndex count = bounds.end_idx - bounds.begin_idx;
        if(count >= 2)
            return refine(bundle, slice,
                          cut_before(bundle, bounds.begin_idx + count / 2),
                          frequencies, Refinement::Bisection);
        return trim_singleton(bundle, slice);
    }
}  // namespace cl::jit::allocation
