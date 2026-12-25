#include "jit/regalloc/allocator_internal.h"

#include "jit/allocation_constraints.h"
#include "jit/regalloc/assignment.h"
#include "jit/regalloc/live_range_scanner.h"
#include "jit/register_allocator.h"

#include <utility>

namespace cl::jit::regalloc
{
    Result<AssignedProblem, RegisterAllocationError>
    assign_registers(const ControlFlowGraph &graph,
                     const AllocationConstraints &constraints)
    {
        using AllocationResult =
            Result<AssignedProblem, RegisterAllocationError>;
        auto [scan, frequencies] =
            CL_TRY(regalloc::scan_live_ranges(graph, constraints));
        const AllocationTarget &target = constraints.target();
        order_connections_for_packing(scan);
        PackedProblem problem = finalize(target, scan, pack(scan), frequencies);

        // Only allocator-created spills occupy the frame below FP.
        AllocationState state = initial_allocation_state(target, problem, 0);
        switch(assign(target, problem, frequencies, state))
        {
            case AssignmentStatus::Complete:
                return AllocationResult::ok(
                    {std::move(problem), std::move(state)});
            case AssignmentStatus::Blocked:
                return AllocationResult::error(
                    RegisterAllocationError::UnsatisfiableRegisterConstraints);
            case AssignmentStatus::FrameOverflow:
                return AllocationResult::error(
                    RegisterAllocationError::FrameOffsetOverflow);
        }
        __builtin_unreachable();
    }
}  // namespace cl::jit::regalloc
