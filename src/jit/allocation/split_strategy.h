#ifndef CL_JIT_ALLOCATION_SPLIT_STRATEGY_H
#define CL_JIT_ALLOCATION_SPLIT_STRATEGY_H

#include "jit/allocation/split.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace cl::jit::allocation
{
    // Estimate the moves introduced by a legal cut if the children receive
    // different locations. Frequencies use the scanner's capped estimates.
    uint64_t cut_cost(const Bundle &bundle, const Slice &slice, const Cut &cut,
                      std::span<const Frequency> frequencies);

    enum class Direction : uint8_t
    {
        Earlier,
        Later
    };

    // Borrow the bundle and frequency intervals. Visit distinct interior
    // cuts on one side of the baseline, nearest first.
    class LoopCutCursor
    {
    public:
        LoopCutCursor(const Bundle &bundle, const SliceBounds &bounds,
                      const Cut &baseline,
                      std::span<const Frequency> frequencies,
                      Direction direction);

        std::optional<Cut> next();

    private:
        const Bundle &bundle_;
        std::span<const Frequency> frequencies_;
        Direction direction_;
        OccurrenceIndex begin_;
        OccurrenceIndex end_;
        size_t interval_ = 0;
        uint64_t coldest_ = 1;
    };

    // The first incompatible occurrence ends the longest compatible prefix.
    inline Cut constraint_cut(const Bundle &bundle, const Slice &slice)
    {
        const auto &conflict = std::get<Incompatible>(slice.requirement);
        assert(slice.bounds.begin_idx < conflict.index &&
               conflict.index < slice.bounds.end_idx);
        return cut_before(bundle, conflict.index);
    }

    // Requires the saved probes from an unsuccessful free search for this
    // nonempty slice. Leave their iterators intact for the availability search.
    std::optional<Cut>
    longest_free_prefix(const Bundle &bundle, const Slice &slice,
                        std::span<const ConflictProbe> conflicts);

    // Borrow the immutable bundle for the duration of the search.
    class CutCursor
    {
    public:
        CutCursor(const Bundle &bundle, const SliceBounds &bounds)
            : bundle_(bundle), bounds_(bounds), index_(bounds.begin_idx)
        {
        }

        // Requests must be nondecreasing. Return the first legal cut whose
        // right child starts at or after p, breaking ties by occurrence index.
        std::optional<Cut> advance_to(Position p);

    private:
        const Bundle &bundle_;
        SliceBounds bounds_;
        OccurrenceIndex index_;
    };

    // Consume the saved register probes in place. Only the first position
    // of the right child needs to be free.
    std::optional<Cut> earliest_available(const Bundle &bundle,
                                          const Slice &slice,
                                          std::span<ConflictProbe> conflicts);

    // Requires a nonempty, splittable slice with compatible requirements.
    // May consume the probes. Discard them before applying the cut.
    Cut pressure_cut(const Bundle &bundle, const Slice &slice,
                     std::span<ConflictProbe> conflicts);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPLIT_STRATEGY_H
