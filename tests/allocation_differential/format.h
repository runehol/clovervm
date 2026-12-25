#ifndef CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
#define CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H

#include "jit/allocation/frequency.h"
#include "jit/allocation/problem.h"
#include "jit/transfer_storage.h"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cl::jit::allocation::differential
{
    struct SplitAction
    {
        OccurrenceAnchor bundle;
        uint64_t slice;
        uint64_t index;
        std::optional<Position> transfer;
    };

    struct Problem
    {
        AllocationTarget target;
        std::vector<StackExtent> fixed_cells;
        std::vector<Frequency> frequencies;
        LiveRangeScan scan;
        std::vector<SplitAction> actions;
    };

    struct FormatError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // Decode version 1 problems with optional split actions. Resolve bundle
    // anchors after packing and check slice indices when each action runs.
    Problem parse_problem(std::string_view text);
}  // namespace cl::jit::allocation::differential

#endif  // CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
