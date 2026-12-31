#ifndef CL_JIT_MACHINE_SSA_LOWERING_H
#define CL_JIT_MACHINE_SSA_LOWERING_H

#include "jit/jit_compilation_error.h"
#include "util/result.h"

namespace cl::jit
{
    class CompilationSession;
    class ControlFlowGraph;

    [[nodiscard]] Result<void, JitCompilationError>
    lower_to_machine_ssa(CompilationSession &session, ControlFlowGraph &graph);

}  // namespace cl::jit

#endif  // CL_JIT_MACHINE_SSA_LOWERING_H
