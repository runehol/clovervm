#ifndef CL_JIT_AARCH64_CFG_EMITTER_H
#define CL_JIT_AARCH64_CFG_EMITTER_H

#include "jit/code_cache.h"
#include "jit/machine_code_emitter.h"
#include "jit/reference_map.h"
#include "jit/reference_map_table.h"

#include <span>
#include <vector>

namespace cl::jit
{
    class AArch64MacroAssembler;
    class ControlFlowGraph;
    class EffectiveAssignments;

    [[nodiscard]] Result<void, JitCodeError>
    add_aarch64_reference_map(ReferenceMapTableBuilder &builder,
                              MachineAddress pc,
                              std::span<const ResolvedLocation> locations);

    // One set of continuation labels per assembly attempt.
    class ReferenceMapBindings
    {
    public:
        void bind(AArch64MacroAssembler &assembler, ReferenceMapId id);

        [[nodiscard]] Result<ReferenceMapTable, JitCodeError>
        finalize(const ControlFlowGraph &graph,
                 AArch64MacroAssembler &assembler,
                 MachineAddress code_address) const;

    private:
        struct PendingReferenceMap
        {
            Label continuation;
            ReferenceMapId id;
        };

        std::vector<PendingReferenceMap> pending_;
    };

    struct AArch64RuntimeTargets
    {
        MachineAddress side_exit_thunk;
        MachineAddress box_f64;
    };

    void generate_aarch64_assembly(const ControlFlowGraph &graph,
                                   const EffectiveAssignments &assignments,
                                   AArch64MacroAssembler &assembler,
                                   AArch64RuntimeTargets targets);

    [[nodiscard]] Result<PublishedCode, JitCodeError>
    emit_aarch64_from_cfg(const ControlFlowGraph &graph,
                          const EffectiveAssignments &assignments,
                          CodeCache &cache, AArch64RuntimeTargets targets);

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_CFG_EMITTER_H
