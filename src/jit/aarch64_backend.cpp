#include "jit/aarch64_backend.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/aarch64_link_register_preservation.h"
#include "jit/aarch64_stubs.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/jit_compiler.h"
#include "jit/machine_ssa_lowering.h"
#include "jit/regalloc/allocator.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <cassert>
#include <utility>

namespace cl::jit
{
    Result<RegisterAllocatedCFG, AArch64CompilationError>
    lower_to_aarch64_machine_ir(CompilationSession &session,
                                ControlFlowGraph &graph,
                                const JitCompilerOptions &options)
    {
        assert(graph.ir_level() == IRLevel::Core);
        auto lowering = lower_to_machine_ssa(session, graph);
        if(!lowering)
        {
            return Result<RegisterAllocatedCFG, AArch64CompilationError>::error(
                std::move(lowering).error());
        }
        assert(graph.ir_level() == IRLevel::MachineSSA);
        insert_aarch64_link_register_preservation(session, graph);

        if(options.observer != nullptr)
        {
            options.observer->on_machine_ssa_ir(graph);
        }
        auto constraints = make_aarch64_allocation_constraints(graph);
        if(!constraints)
        {
            return Result<RegisterAllocatedCFG, AArch64CompilationError>::error(
                constraints.error());
        }
        Result<RegisterAllocatedCFG, RegisterAllocationError> allocation =
            regalloc::allocate_and_materialize(session, graph,
                                               constraints.value());
        if(!allocation)
        {
            return Result<RegisterAllocatedCFG, AArch64CompilationError>::error(
                std::move(allocation).error());
        }
        if(options.observer != nullptr)
        {
            const RegisterAllocatedCFG &machine = allocation.value();
            options.observer->on_machine_ir(*machine.graph,
                                            machine.assignments);
        }
        return Result<RegisterAllocatedCFG, AArch64CompilationError>::ok(
            std::move(allocation).value());
    }

    Result<AArch64CompiledCode, AArch64CompilationError>
    compile_to_aarch64(CompilationSession &session, ControlFlowGraph &graph,
                       CodeCache &cache, MachineAddress side_exit_thunk,
                       const JitCompilerOptions &options)
    {
        ThreadState &thread = session.thread_state();
        auto stubs = thread.get_machine()->aarch64_stubs(thread);
        if(!stubs)
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                stubs.error());
        auto allocation = lower_to_aarch64_machine_ir(session, graph, options);
        if(!allocation)
        {
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                std::move(allocation).error());
        }
        const RegisterAllocatedCFG &machine = allocation.value();
        Result<PublishedCode, JitCodeError> emission =
            emit_aarch64_from_cfg(*machine.graph, machine.assignments, cache,
                                  {side_exit_thunk, (*stubs)->box_f64()});
        if(!emission)
        {
            return Result<AArch64CompiledCode, AArch64CompilationError>::error(
                std::move(emission).error());
        }
        return Result<AArch64CompiledCode, AArch64CompilationError>::ok(
            {std::move(emission).value(),
             machine.assignments.frame_layout().spill_slots()});
    }

}  // namespace cl::jit
