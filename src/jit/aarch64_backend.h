#ifndef CL_JIT_AARCH64_BACKEND_H
#define CL_JIT_AARCH64_BACKEND_H

#include "jit/allocation_publication.h"
#include "jit/code_cache.h"
#include "jit/emission_assignments.h"
#include "jit/register_allocator.h"

#include <cstdint>
#include <variant>

namespace cl::jit
{
    class CompilationSession;
    class ControlFlowGraph;
    struct JitCompilerOptions;

    using AArch64CompilationError =
        std::variant<RegisterAllocationError, JitCodeError>;

    Result<RegisterAllocatedCFG, RegisterAllocationError>
    allocate_and_materialize(CompilationSession &session,
                             const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints);

    struct AArch64CompiledCode
    {
        PublishedCode code;
        uint32_t managed_frame_spill_extent;
    };

    [[nodiscard]] Result<AArch64CompiledCode, AArch64CompilationError>
    compile_to_aarch64(CompilationSession &session, ControlFlowGraph &graph,
                       CodeCache &cache, MachineAddress side_exit_thunk,
                       const JitCompilerOptions &options);

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_BACKEND_H
