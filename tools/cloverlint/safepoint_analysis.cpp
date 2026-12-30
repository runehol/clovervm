#include "safepoint_analysis.h"

#include <algorithm>
#include <queue>

namespace cloverlint
{
    SafepointAnalysis::SafepointAnalysis(
        const CallGraph &graph, std::span<const FunctionId> extra_seeds)
        : reachable_(graph.size()), witness_(graph.size())
    {
        std::queue<FunctionId> pending;
        for(FunctionId id = 0; id < graph.size(); ++id)
        {
            if(graph.name(id) == "cl::run_interpreter" ||
               graph.name(id) == "cl::ThreadState::poll_safepoint")
            {
                reachable_[id] = true;
                pending.push(id);
            }
        }

        for(auto id: extra_seeds)
            if(!reachable_[id])
            {
                reachable_[id] = true;
                pending.push(id);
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
