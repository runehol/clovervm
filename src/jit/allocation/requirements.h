#ifndef CL_JIT_ALLOCATION_REQUIREMENTS_H
#define CL_JIT_ALLOCATION_REQUIREMENTS_H

#include "jit/allocation/problem.h"

#include <span>
#include <vector>

namespace cl::jit::allocation
{
    // Requires a finalized occurrence order whose length fits in
    // OccurrenceIndex.
    std::vector<OccurrenceIndex>
    build_next_change(const AllocationTarget &target,
                      std::span<const Occurrence> occurrences);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_REQUIREMENTS_H
