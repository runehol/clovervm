#ifndef CL_CLOVERLINT_CALL_GRAPH_H
#define CL_CLOVERLINT_CALL_GRAPH_H

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cloverlint
{
    using FunctionId = size_t;

    struct SourceLocation
    {
        std::string file;
        unsigned line;
        unsigned column;
    };

    struct CallEdge
    {
        FunctionId caller;
        FunctionId callee;
        SourceLocation location;
    };

    class CallGraph
    {
    public:
        FunctionId add_function(std::string identity, std::string name);
        std::optional<FunctionId>
        find_function(const std::string &identity) const;
        void add_call(CallEdge edge);
        void mark_indirect(FunctionId caller) { indirect_.push_back(caller); }
        std::span<const FunctionId> indirect_callers() const
        {
            return indirect_;
        }
        size_t size() const { return functions_.size(); }
        const std::string &name(FunctionId id) const
        {
            return functions_[id].name;
        }
        std::span<const CallEdge> callers(FunctionId id) const
        {
            return functions_[id].callers;
        }

    private:
        struct Function
        {
            std::string name;
            std::vector<CallEdge> callers;
        };
        std::unordered_map<std::string, FunctionId> ids_;
        std::vector<Function> functions_;
        std::vector<FunctionId> indirect_;
    };

    class CallReachability
    {
    public:
        CallReachability(const CallGraph &graph,
                         bool (*seed)(const std::string &),
                         std::span<const FunctionId> extra_seeds = {});
        bool reaches_seed(FunctionId id) const { return reachable_[id]; }
        std::vector<CallEdge> explain(FunctionId id) const;

    private:
        std::vector<bool> reachable_;
        std::vector<std::optional<CallEdge>> witness_;
    };
}  // namespace cloverlint

#endif
