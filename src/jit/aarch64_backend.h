#ifndef CL_JIT_AARCH64_BACKEND_H
#define CL_JIT_AARCH64_BACKEND_H

#include "jit/code_cache.h"
#include "jit/emission_assignments.h"
#include "jit/frame_layout.h"
#include "jit/register_allocation_error.h"
#include "util/result.h"

#include <variant>

namespace cl::jit
{
    class CompilationSession;
    class ControlFlowGraph;
    struct JitCompilerOptions;

    using AArch64CompilationError =
        std::variant<RegisterAllocationError, JitCodeError>;

    struct AArch64CompiledCode
    {
        PublishedCode code;
        FrameLayout frame_layout;
    };

    // Lower the Core graph to MachineSSA in place. The session owns both
    // that graph and the returned Machine graph.
    [[nodiscard]] Result<RegisterAllocatedCFG, AArch64CompilationError>
    lower_to_aarch64_machine_ir(CompilationSession &session,
                                ControlFlowGraph &graph,
                                const JitCompilerOptions &options);

    [[nodiscard]] Result<AArch64CompiledCode, AArch64CompilationError>
    compile_to_aarch64(CompilationSession &session, ControlFlowGraph &graph,
                       CodeCache &cache, MachineAddress side_exit_thunk,
                       const JitCompilerOptions &options);

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_BACKEND_H
