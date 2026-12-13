#ifndef CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H
#define CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H

#include "call_graph.h"

#include <optional>
#include <set>
#include <vector>

namespace cloverlint
{
    class SafepointAnalysis
    {
    public:
        explicit SafepointAnalysis(const CallGraph &graph);
        bool may_safepoint(FunctionId id) const { return reachable_[id]; }
        bool preserves_freshness(FunctionId id, ParameterSlot parameter) const
        {
            return preserved_.contains({id, parameter});
        }
        std::vector<CallEdge> explain(FunctionId id) const;

    private:
        std::set<Parameter> preserved_;
        std::vector<bool> reachable_;
        std::vector<std::optional<CallEdge>> witness_;
    };
}  // namespace cloverlint
#endif
