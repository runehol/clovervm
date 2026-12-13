#include "safepoint_analysis.h"

#include <algorithm>
#include <queue>

namespace cloverlint
{
    SafepointAnalysis::SafepointAnalysis(const CallGraph &graph)
        : reachable_(graph.size()), witness_(graph.size())
    {
        std::queue<FunctionId> pending;
        for(FunctionId id = 0; id < graph.size(); ++id)
        {
            if(graph.name(id) == "cl::run_interpreter")
            {
                reachable_[id] = true;
                pending.push(id);
            }
        }

        // The first edge reaching a caller gives a shortest path to the seed.
        while(!pending.empty())
        {
            auto callee = pending.front();
            pending.pop();
            for(const auto &edge: graph.callers(callee))
            {
                if(reachable_[edge.caller])
                    continue;
                reachable_[edge.caller] = true;
                witness_[edge.caller] = edge;
                pending.push(edge.caller);
            }
        }

        // Start with no guarantees. Recursive forwarding alone cannot
        // establish a guarantee without a proven reload.
        bool changed;
        do
        {
            changed = false;
            for(const auto &[param, requirements]: graph.requirements())
            {
                if(!may_safepoint(param.first) || preserved_.contains(param) ||
                   requirements.unknown_write)
                    continue;
                if(std::ranges::all_of(
                       requirements.calls, [&](const ReferenceCall &call) {
                           return !may_safepoint(call.callee) ||
                                  (call.forwarded &&
                                   preserves_freshness(call.callee,
                                                       *call.forwarded));
                       }))
                {
                    preserved_.insert(param);
                    changed = true;
                }
            }
        }
        while(changed);
    }

    std::vector<CallEdge> SafepointAnalysis::explain(FunctionId id) const
    {
        std::vector<CallEdge> path;
        while(witness_[id])
        {
            path.push_back(*witness_[id]);
            id = witness_[id]->callee;
        }
        return path;
    }
}  // namespace cloverlint
