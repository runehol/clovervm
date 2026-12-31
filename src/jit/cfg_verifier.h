#ifndef CL_JIT_CFG_VERIFIER_H
#define CL_JIT_CFG_VERIFIER_H

#include <span>
#include <string>

namespace cl::jit
{
    class ControlFlowGraph;
    struct UnresolvedReferenceMap;

    struct CfgVerificationResult
    {
        bool valid;
        std::string message;
    };

    [[nodiscard]] CfgVerificationResult
    verify_reference_map_areas(const ControlFlowGraph &graph,
                               std::span<const UnresolvedReferenceMap> maps);

    [[nodiscard]] CfgVerificationResult
    verify_cfg(const ControlFlowGraph &graph);

}  // namespace cl::jit

#endif  // CL_JIT_CFG_VERIFIER_H
