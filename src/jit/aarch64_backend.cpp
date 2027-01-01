#include "jit/aarch64_backend.h"

#include "jit/aarch64_allocation_constraints.h"
#include "jit/aarch64_cfg_emitter.h"
#include "jit/aarch64_stubs.h"
#include "jit/compilation_session.h"
#include "jit/emission_assignments.h"
#include "jit/jit_compiler.h"
#include "jit/machine_ssa_lowering.h"
#include "jit/regalloc/allocator.h"
#include "runtime/machine_address_internal.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <atomic>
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

    Result<PublishedCode, AArch64CompilationError>
    compile_to_aarch64(CompilationSession &session, ControlFlowGraph &graph,
                       CodeCache &cache, MachineAddress side_exit_thunk,
                       const JitCompilerOptions &options)
    {
        ThreadState &thread = session.thread_state();
        VirtualMachine &vm = *thread.get_machine();
        auto stubs = vm.aarch64_stubs(thread);
        if(!stubs)
            return Result<PublishedCode, AArch64CompilationError>::error(
                stubs.error());
        auto allocation = lower_to_aarch64_machine_ir(session, graph, options);
        if(!allocation)
        {
            return Result<PublishedCode, AArch64CompilationError>::error(
                std::move(allocation).error());
        }
        const RegisterAllocatedCFG &machine = allocation.value();
        // The generated LDRB mirrors SafepointRequests::pending()'s relaxed
        // load.
        static_assert(sizeof(std::atomic<bool>) == 1);
        static_assert(std::atomic<bool>::is_always_lock_free);
        const MachineAddress pending =
            cl::detail::MachineAddressAccess::from_pointer(
                vm.safepoint_requests().pending_address());
        Result<PublishedCode, JitCodeError> emission = emit_aarch64_from_cfg(
            *machine.graph, machine.assignments, cache,
            {side_exit_thunk, (*stubs)->entries(), pending});
        if(!emission)
        {
            return Result<PublishedCode, AArch64CompilationError>::error(
                std::move(emission).error());
        }
        return Result<PublishedCode, AArch64CompilationError>::ok(
            std::move(emission).value());
    }

}  // namespace cl::jit
