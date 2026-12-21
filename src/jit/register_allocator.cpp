#include "jit/register_allocator.h"

#include "jit/allocation_materializer.h"
#include "jit/allocation_publication.h"
#include "jit/register_allocator_internal.h"

#include <utility>

namespace cl::jit
{
    Result<PreparedAllocationProblem, RegisterAllocationError>
    prepare_register_allocation(const ControlFlowGraph &graph,
                                const AllocationConstraints &constraints)
    {
        auto scan = scan_live_ranges(graph, constraints);
        if(!scan)
        {
            return propagate_failure(std::move(scan));
        }
        PreparedAllocationProblem problem =
            build_initial_bundles(std::move(scan).value());
        verify_prepared_allocation(problem);
        return Result<PreparedAllocationProblem, RegisterAllocationError>::ok(
            std::move(problem));
    }

    Result<PublishedAllocation, RegisterAllocationError>
    allocate_registers(const ControlFlowGraph &graph,
                       const AllocationConstraints &constraints)
    {
        auto problem = CL_TRY(prepare_register_allocation(graph, constraints));
        auto allocation = CL_TRY(assign_bundles(problem, constraints));
        auto layout = CL_TRY(AllocationFrameLayout::create(
            graph, allocation.spill_slot_count()));
        auto published = publish_allocation(problem, allocation, layout);
        verify_published_allocation(graph, problem, allocation, constraints,
                                    published);
        return Result<PublishedAllocation, RegisterAllocationError>::ok(
            std::move(published));
    }

    Result<MaterializedAllocation, RegisterAllocationError>
    allocate_registers(CompilationSession &session, ControlFlowGraph &graph,
                       const AllocationConstraints &constraints)
    {
        auto problem_result = prepare_register_allocation(graph, constraints);
        if(!problem_result)
        {
            return propagate_failure(std::move(problem_result));
        }
        PreparedAllocationProblem problem = std::move(problem_result).value();

        auto allocation_result = assign_bundles(problem, constraints);
        if(!allocation_result)
        {
            return propagate_failure(std::move(allocation_result));
        }
        RegisterAllocationResult allocation =
            std::move(allocation_result).value();

        return materialize_allocation(session, graph, problem, constraints,
                                      allocation);
    }

}  // namespace cl::jit
