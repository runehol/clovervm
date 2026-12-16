#ifndef CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H
#define CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H

#include "call_graph.h"

#include <optional>
#include <vector>

namespace cloverlint
{
    class SafepointAnalysis
    {
    public:
        explicit SafepointAnalysis(
            const CallGraph &graph,
            std::span<const FunctionId> extra_seeds = {});
        bool may_safepoint(FunctionId id) const { return reachable_[id]; }
        std::vector<CallEdge> explain(FunctionId id) const;

    private:
        std::vector<bool> reachable_;
        std::vector<std::optional<CallEdge>> witness_;
    };
}  // namespace cloverlint
#endif
