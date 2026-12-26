#include "jit/aarch64_backend.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/aarch64_link_register_preservation.h"
#include "jit/emission_assignments.h"
#include "jit/jit_compiler.h"
#include "jit/regalloc/allocator.h"
#include "jit/side_exit_lowering.h"

#include <cassert>
#include <utility>

namespace cl::jit
{
    Result<RegisterAllocatedCFG, RegisterAllocationError>
    allocate_and_materialize(CompilationSession &session,
                             const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints)
    {
        auto published = CL_TRY(allocate_registers(graph, constraints));
        auto [materialized, overlay] =
            materialize_cfg(session, graph, published.transfers(),
                            constraints.target().materialization_scratch());
        const uint32_t extent = published.managed_frame_spill_extent();
        return Result<RegisterAllocatedCFG, RegisterAllocationError>::ok(
            {materialized,
             {std::move(published).take_occurrences(), std::move(overlay)},
             extent});
    }

    Result<AArch64CompiledCode, AArch64CompilationError>
    compile_to_aarch64(CompilationSession &session, ControlFlowGraph &graph,
                       CodeCache &cache, MachineAddress side_exit_thunk,
                       const JitCompilerOptions &options)
    {
        assert(graph.ir_level() == IRLevel::Core);
        SunkInstructionIds sunk_instructions =
            select_side_exit_sunk_instructions(graph);
        auto lowering = lower_side_exits(session, graph, sunk_instructions);
        if(!lowering)
        {
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                std::move(lowering).error());
        }
        assert(graph.ir_level() == IRLevel::MachineSSA);
        insert_aarch64_link_register_preservation(session, graph);

        if(options.observer != nullptr)
        {
            options.observer->on_machine_ssa_ir(graph);
        }
        AllocationConstraints constraints =
            make_aarch64_allocation_constraints(graph);
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, graph, constraints);
        if(!allocation)
        {
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                std::move(allocation).error());
        }
        const auto &[machine_graph, assignments, spill_extent] =
            allocation.value();
        if(options.observer != nullptr)
        {
            options.observer->on_machine_ir(*machine_graph, assignments);
        }
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *machine_graph, assignments, cache, side_exit_thunk);
        if(!emission)
        {
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                std::move(emission).error());
        }
        return Result<AArch64CompiledCode, AArch64CompilationError>::ok(
            {std::move(emission).value(), spill_extent});
    }

}  // namespace cl::jit
