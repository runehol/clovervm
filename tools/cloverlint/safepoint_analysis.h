#ifndef CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H
#define CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H

#include "call_graph.h"

#include <optional>
#include <set>
#include <vector>

namespace cloverlint
{
    struct Freshness
    {
        bool unknown = true;
        std::set<ParameterSlot> dependencies;
        bool join(const Freshness &other);
        bool operator==(const Freshness &) const = default;
    };

    struct ParameterEffects
    {
        bool may_write = false;
        bool may_escape = false;
        bool operator==(const ParameterEffects &) const = default;
    };

    struct FunctionEffects
    {
        bool may_safepoint = false;
        std::map<ParameterSlot, ParameterEffects> parameters;
        std::map<ParameterSlot, Freshness> outputs;
        std::optional<Freshness> result;
    };

    class SafepointAnalysis
    {
    public:
        explicit SafepointAnalysis(const CallGraph &graph);
        bool may_safepoint(FunctionId id) const
        {
            return effects_[id].may_safepoint;
        }
        const FunctionEffects &effects(FunctionId id) const
        {
            return effects_[id];
        }
        bool preserves_freshness(FunctionId id, ParameterSlot parameter) const
        {
            const auto &outputs = effects_[id].outputs;
            auto it = outputs.find(parameter);
            if(it == outputs.end() || it->second.unknown)
                return false;
            const auto &inputs = it->second.dependencies;
            return inputs.empty() ||
                   (inputs.size() == 1 && inputs.contains(parameter));
        }
        std::vector<CallEdge> explain(FunctionId id) const;

    private:
        std::vector<FunctionEffects> effects_;
        std::vector<std::optional<CallEdge>> witness_;
    };
}  // namespace cloverlint
#endif
