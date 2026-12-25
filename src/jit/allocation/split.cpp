#include "jit/allocation/split.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace cl::jit::allocation
{
    bool legal_cut(const Bundle &bundle, const SliceBounds &bounds,
                   const Cut &cut)
    {
        const auto &[begin, end, incoming, outgoing] = bounds;
        const auto &occurrences = bundle.occurrences;
        assert(begin <= end && end <= occurrences.size());
        const OccurrenceIndex k = cut.index;
        if(k < begin || k > end)
            return false;
        if(!cut.transfer)
            return begin < k && k < end &&
                   occurrences[k].kind == OccurrenceKind::Def;

        const Position p = *cut.transfer;
        if(p != early(p))
            return false;

        // Outer endpoints are strict. Adjacent occurrences can share a point.
        if(k == begin)
        {
            if(!incoming || p <= *incoming)
                return false;
        }
        else if(occurrences[k - 1].order_position() > p)
            return false;

        if(k == end)
            return outgoing && p < *outgoing;
        const Occurrence &right = occurrences[k];
        return right.kind == OccurrenceKind::Use && p <= right.order_position();
    }

    SplitBounds split_bounds(const SliceBounds &parent, const Cut &cut)
    {
        SliceBounds left = parent;
        SliceBounds right = parent;
        left.end_idx = cut.index;
        right.begin_idx = cut.index;
        left.outgoing = cut.transfer;
        right.incoming = cut.transfer;

        // Receivers at the same point share the original source.
        if(left.incoming == left.outgoing)
            left.outgoing.reset();
        if(right.incoming == right.outgoing)
            right.outgoing.reset();
        return {left, right};
    }

    namespace
    {
        auto parent_position(const AllocationState &state, auto &ids,
                             SliceId parent)
        {
            // Equal starts imply an empty preceding slice, so incoming
            // points strictly increase within each group of equal starts.
            const auto key = [&](SliceId id) {
                const SliceBounds &b = state.slice(id).bounds;
                return std::pair{b.begin_idx, b.incoming};
            };
            return std::ranges::lower_bound(ids, key(parent), {}, key);
        }
    }  // namespace

    bool can_split(const PackedProblem &problem, const AllocationState &state,
                   SliceId parent, const Cut &cut)
    {
        if(parent.value() >= state.slices.size() ||
           state.slice_assignment(parent))
            return false;
        const Slice &slice = state.slice(parent);
        if(!legal_cut(problem.bundle(slice.bundle), slice.bounds, cut))
            return false;

        // A retired parent shares its key with its left child.
        const auto &ids = state.partition(slice.bundle).slices;
        const auto it = parent_position(state, ids, parent);
        return it != ids.end() && *it == parent;
    }

    SplitResult split(const AllocationTarget &target,
                      const PackedProblem &problem, AllocationState &state,
                      SliceId parent, const Cut &cut)
    {
        assert(parent.value() < state.slices.size());
        assert(!state.slice_assignment(parent));
        const BundleId id = state.slice(parent).bundle;
        const SliceBounds &bounds = state.slice(parent).bounds;
        assert(legal_cut(problem.bundle(id), bounds, cut));

        auto &ids = state.partition(id).slices;
        const auto it = parent_position(state, ids, parent);
        assert(it != ids.end() && *it == parent);

        // Appending may invalidate bounds, but not the partition iterator.
        const SplitBounds children = split_bounds(bounds, cut);
        state.pending.remove(parent);
        const SliceId left =
            state.add_slice(make_slice(target, problem, id, children.left));
        const SliceId right =
            state.add_slice(make_slice(target, problem, id, children.right));
        *it = left;
        ids.insert(it + 1, right);
        return SplitResult{left, right};
    }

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
            return Cut{k, second.order_position()};
        }

        const Position point = bundle.occurrences[begin].order_position();
        // A definition has no incoming point. For a use, prefer the left cut.
        if(incoming && *incoming < point)
            return Cut{begin, point};
        if(outgoing && point < *outgoing)
            return Cut{end, point};
        return std::nullopt;
    }
}  // namespace cl::jit::allocation
