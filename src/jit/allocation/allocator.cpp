#include "jit/allocation/allocator_internal.h"

#include "jit/allocation/assignment.h"
#include "jit/allocation/live_range_scanner.h"
#include "jit/allocation_constraints.h"
#include "jit/register_allocator.h"

#include <utility>

namespace cl::jit::allocation::detail
{
    Result<AssignedProblem, RegisterAllocationError>
    allocate(const ControlFlowGraph &graph,
             const AllocationConstraints &constraints)
    {
        using AllocationResult =
            Result<AssignedProblem, RegisterAllocationError>;
        auto [scan, frequencies] =
            CL_TRY(allocation::scan_live_ranges(graph, constraints));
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
}  // namespace cl::jit::allocation::detail
