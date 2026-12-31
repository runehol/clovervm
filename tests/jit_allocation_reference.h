#ifndef CL_TESTS_JIT_ALLOCATION_REFERENCE_H
#define CL_TESTS_JIT_ALLOCATION_REFERENCE_H

#include "jit/regalloc/allocation_state.h"
#include "jit/regalloc/publication.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace cl::jit::regalloc::test
{
    // Reconstruct each run without consulting the bundle coverage tables.
    std::vector<Interval> reference_coverage(const Bundle &bundle,
                                             const SliceBounds &bounds);

    void check_assignment(const AllocationTarget &target,
                          const PackedProblem &problem,
                          const AllocationState &state);

    void check_parallel_transfer(const ParallelTransfer &phase);

    std::pair<OccurrenceAssignments, RegisterTransferPlan>
    publish_and_check(const PackedProblem &problem,
                      const RegisterAllocationResult &assigned);

    void check_histories(const AllocationTarget &target,
                         const PackedProblem &problem, int32_t spill_boundary);
}  // namespace cl::jit::regalloc::test

#endif  // CL_TESTS_JIT_ALLOCATION_REFERENCE_H
