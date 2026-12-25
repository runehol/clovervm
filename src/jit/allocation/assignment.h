#ifndef CL_JIT_ALLOCATION_ASSIGNMENT_H
#define CL_JIT_ALLOCATION_ASSIGNMENT_H

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/frequency.h"

#include <cstdint>
#include <span>

namespace cl::jit::allocation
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
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_ASSIGNMENT_H
