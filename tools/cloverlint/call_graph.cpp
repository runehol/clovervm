#include "call_graph.h"

#include <queue>
#include <utility>

namespace cloverlint
{
    FunctionId CallGraph::add_function(std::string identity, std::string name)
    {
        auto [it, inserted] = ids_.try_emplace(std::move(identity), size());
        if(inserted)
            functions_.push_back({std::move(name), {}});
        return it->second;
    }

    std::optional<FunctionId>
    CallGraph::find_function(const std::string &identity) const
    {
        auto it = ids_.find(identity);
        if(it == ids_.end())
            return std::nullopt;
        return it->second;
    }

    void CallGraph::add_call(CallEdge edge)
    {
        functions_[edge.callee].callers.push_back(std::move(edge));
    }

    CallReachability::CallReachability(const CallGraph &graph,
                                       bool (*seed)(const std::string &),
                                       std::span<const FunctionId> extra_seeds)
        : reachable_(graph.size()), witness_(graph.size())
    {
        std::queue<FunctionId> pending;
        for(FunctionId id = 0; id < graph.size(); ++id)
        {
            if(seed(graph.name(id)))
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

    std::vector<CallEdge> CallReachability::explain(FunctionId id) const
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
