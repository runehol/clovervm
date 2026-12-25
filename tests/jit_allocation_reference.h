#ifndef CL_TESTS_JIT_ALLOCATION_REFERENCE_H
#define CL_TESTS_JIT_ALLOCATION_REFERENCE_H

#include "jit/allocation/allocation_state.h"

#include <vector>

namespace cl::jit::allocation::test
{
    // Reconstruct each run without consulting the bundle coverage tables.
    std::vector<Interval> reference_coverage(const Bundle &bundle,
                                             const SliceBounds &bounds);

    void check_assignment(const PackedProblem &problem,
                          const AllocationState &state);
}  // namespace cl::jit::allocation::test

#endif  // CL_TESTS_JIT_ALLOCATION_REFERENCE_H
