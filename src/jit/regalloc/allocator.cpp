#include "jit/regalloc/allocator.h"

#include "jit/allocation_constraints.h"
#include "jit/regalloc/allocator_internal.h"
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
        using AssignRegistersResult =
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
                return AssignRegistersResult::ok(
                    {std::move(problem), std::move(state)});
            case AssignmentStatus::Blocked:
                return AssignRegistersResult::error(
                    RegisterAllocationError::UnsatisfiableRegisterConstraints);
            case AssignmentStatus::FrameOverflow:
                return AssignRegistersResult::error(
                    RegisterAllocationError::FrameOffsetOverflow);
        }
        __builtin_unreachable();
    }

    Result<RegisterAllocation, RegisterAllocationError>
    allocate_registers(const ControlFlowGraph &graph,
                       const AllocationConstraints &constraints)
    {
        AssignedProblem assigned_problem =
            CL_TRY(assign_registers(graph, constraints));
        auto [occurrence_assignments, transfer_plan] =
            publish(assigned_problem.problem, assigned_problem.state);
        return Result<RegisterAllocation, RegisterAllocationError>::ok(
            {std::move(occurrence_assignments),
             RegisterTransferSchedule::attach_transfers(
                 graph, std::move(transfer_plan)),
             assigned_problem.managed_frame_spill_extent()});
    }

    Result<RegisterAllocatedCFG, RegisterAllocationError>
    allocate_and_materialize(CompilationSession &session,
                             const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints)
    {
        RegisterAllocation published =
            CL_TRY(regalloc::allocate_registers(graph, constraints));
        auto [materialized, overlay] =
            materialize_cfg(session, graph, published.transfer_schedule,
                            constraints.target().materialization_scratch());
        return Result<RegisterAllocatedCFG, RegisterAllocationError>::ok(
            {materialized,
             {std::move(published.occurrence_assignments), std::move(overlay)},
             published.managed_frame_spill_extent});
    }
}  // namespace cl::jit::regalloc
