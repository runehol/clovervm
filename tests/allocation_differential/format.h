#ifndef CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
#define CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H

#include "jit/allocation/frequency.h"
#include "jit/allocation/problem.h"
#include "jit/transfer_storage.h"

#include <stdexcept>
#include <string_view>
#include <vector>

namespace cl::jit::allocation::differential
{
    struct Problem
    {
        AllocationTarget target;
        std::vector<StackExtent> fixed_cells;
        std::vector<Frequency> frequencies;
        LiveRangeScan scan;
    };

    struct FormatError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    // Decodes a version 1 problem without actions. Feasibility is a separate
    // check.
    Problem parse_problem(std::string_view text);
}  // namespace cl::jit::allocation::differential

#endif  // CL_ALLOCATOR_DIFFERENTIAL_FORMAT_H
