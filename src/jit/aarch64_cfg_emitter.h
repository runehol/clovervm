#ifndef CL_JIT_AARCH64_CFG_EMITTER_H
#define CL_JIT_AARCH64_CFG_EMITTER_H

#include "jit/code_cache.h"

namespace cl::jit
{
    class AArch64MacroAssembler;
    class ControlFlowGraph;
    class EffectiveAssignments;
    class LocationAssignments;
    class RegisterMoveInstruction;
    class RegisterLoadStackInstruction;
    class RegisterStoreStackInstruction;

    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterMoveInstruction move);
    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterLoadStackInstruction load);
    void emit_aarch64_copy(AArch64MacroAssembler &assembler,
                           RegisterStoreStackInstruction store);

    void generate_aarch64_assembly(const ControlFlowGraph &graph,
                                   const LocationAssignments &locations,
                                   AArch64MacroAssembler &assembler,
                                   MachineAddress side_exit_thunk);

    [[nodiscard]] Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &graph,
                          const LocationAssignments &locations,
                          CodeCache &cache, MachineAddress side_exit_thunk);

    [[nodiscard]] Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &original,
                          const ControlFlowGraph &graph,
                          const EffectiveAssignments &assignments,
                          CodeCache &cache, MachineAddress side_exit_thunk);

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_CFG_EMITTER_H
