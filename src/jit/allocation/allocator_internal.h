#ifndef CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H
#define CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/packing.h"
#include "object_model/value.h"
#include "util/result.h"

#include <cassert>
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

        // Value slots below FP, including alignment padding. Widen before
        // negating because the lowest valid byte offset is INT32_MIN.
        uint32_t managed_frame_spill_extent() const
        {
            constexpr int64_t slot_size = sizeof(Value);
            const int64_t bytes = -int64_t(state.spill_region.boundary());
            assert(bytes >= 0 && bytes % slot_size == 0);
            return static_cast<uint32_t>(bytes / slot_size);
        }
    };

    // Requires published MachineSSA with no fixed stack cells below FP.
    Result<AssignedProblem, RegisterAllocationError>
    allocate(const ControlFlowGraph &graph,
             const AllocationConstraints &constraints);
}  // namespace cl::jit::allocation::detail

#endif  // CL_JIT_ALLOCATION_ALLOCATOR_INTERNAL_H
