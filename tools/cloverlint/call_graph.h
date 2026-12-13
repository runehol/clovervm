#ifndef CL_CLOVERLINT_CALL_GRAPH_H
#define CL_CLOVERLINT_CALL_GRAPH_H

#include <cstddef>
#include <map>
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

    using Parameter = std::pair<FunctionId, unsigned>;

    // Calls on paths to a return without a subsequent root reload. A call
    // must either be safepoint-free or preserve the forwarded parameter.
    struct ReferenceCall
    {
        FunctionId callee;
        std::optional<unsigned> forwarded;
    };

    struct ReferenceRequirements
    {
        std::vector<ReferenceCall> calls;
        bool unknown_write = false;
    };

    class CallGraph
    {
    public:
        FunctionId add_function(std::string identity, std::string name);
        std::optional<FunctionId>
        find_function(const std::string &identity) const;
        void add_call(CallEdge edge);
        ReferenceRequirements &requirements(Parameter param)
        {
            return requirements_[param];
        }
        const auto &requirements() const { return requirements_; }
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
        std::map<Parameter, ReferenceRequirements> requirements_;
    };
}  // namespace cloverlint

#endif
