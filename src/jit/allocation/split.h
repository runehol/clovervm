#ifndef CL_JIT_ALLOCATION_SPLIT_H
#define CL_JIT_ALLOCATION_SPLIT_H

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/packing.h"

#include <cassert>
#include <optional>

namespace cl::jit::allocation
{
    struct Cut
    {
        OccurrenceIndex index;
        // Absent when the right child starts with an independent definition.
        std::optional<Position> transfer;

        friend bool operator==(Cut, Cut) = default;
    };

    // Requires an interior occurrence index in the slice. Choose the latest
    // legal transfer point unless the right side starts a new value.
    inline Cut cut_before(const Bundle &bundle, OccurrenceIndex index)
    {
        assert(index > 0 && index < bundle.occurrences.size());
        const Occurrence &right = bundle.occurrences[index];
        if(right.kind == OccurrenceKind::Def)
            return {index, std::nullopt};
        return {index, right.order_position()};
    }

    // Structural checks use valid bounds and are independent of placement.
    // Applying a cut also requires the slice to be unassigned.
    bool legal_cut(const Bundle &bundle, const SliceBounds &bounds,
                   const Cut &cut);

    struct SplitBounds
    {
        SliceBounds left;
        SliceBounds right;
    };

    // Requires a legal cut of a slice in a valid partition.
    SplitBounds split_bounds(const SliceBounds &parent, const Cut &cut);

    struct SplitResult
    {
        SliceId left;
        SliceId right;
    };

    // Validate an arbitrary request before applying it.
    bool can_split(const PackedProblem &problem, const AllocationState &state,
                   SliceId parent, const Cut &cut);

    // Requires an active, unassigned parent and a legal cut.
    SplitResult split(const AllocationTarget &target,
                      const PackedProblem &problem, AllocationState &state,
                      SliceId parent, const Cut &cut);

    struct SingletonTrims
    {
        Position point;
        bool left;
        bool right;
    };

    // Both trims cut at the occurrence's order position. A definition has
    // no incoming point. A use can retain a continuation on either side.
    inline SingletonTrims singleton_trims(const Bundle &bundle,
                                          const SliceBounds &bounds)
    {
        assert(bounds.end_idx - bounds.begin_idx == 1);
        const Position point =
            bundle.occurrences[bounds.begin_idx].order_position();
        return {point, bounds.incoming && *bounds.incoming < point,
                bounds.outgoing && point < *bounds.outgoing};
    }

    // Return a fallback cut iff the slice is splittable.
    std::optional<Cut> find_cut(const Bundle &bundle,
                                const SliceBounds &bounds);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPLIT_H
