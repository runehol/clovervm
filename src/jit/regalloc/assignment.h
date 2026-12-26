#ifndef CL_JIT_REGALLOC_ASSIGNMENT_H
#define CL_JIT_REGALLOC_ASSIGNMENT_H

#include "jit/regalloc/allocation_state.h"
#include "jit/regalloc/frequency.h"

#include <cstdint>
#include <span>

namespace cl::jit::regalloc
{
    enum class AssignmentStatus : uint8_t
    {
        Complete,
        Blocked,
        FrameOverflow
    };

    // Start with the initial state for this finalized problem. On failure
    // the unsuccessful slice remains at the head of the pending queue.
    [[nodiscard]] AssignmentStatus
    assign(const AllocationTarget &target, const PackedProblem &problem,
           std::span<const Frequency> frequencies, AllocationState &state);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_ASSIGNMENT_H
