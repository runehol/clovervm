#include "call_graph.h"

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
}  // namespace cloverlint
