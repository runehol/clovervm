#ifndef CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H
#define CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/packing.h"
#include "util/result.h"

#include <cstdint>

namespace cl::jit
{
    class AllocationConstraints;
    class ControlFlowGraph;
    enum class RegisterAllocationError : uint8_t;
}  // namespace cl::jit

namespace cl::jit::allocation::detail
{
    // Internal to the driver and its tests. Publication borrows both fields.
    struct AssignedProblem
    {
        PackedProblem problem;
        AllocationState state;
    };

    // Requires published MachineSSA with no fixed stack cells below FP.
    Result<AssignedProblem, RegisterAllocationError>
    allocate(const ControlFlowGraph &graph,
             const AllocationConstraints &constraints);
}  // namespace cl::jit::allocation::detail

#endif  // CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H
