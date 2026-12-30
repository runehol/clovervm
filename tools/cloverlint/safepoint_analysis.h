#ifndef CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H
#define CL_CLOVERLINT_SAFEPOINT_ANALYSIS_H

#include "call_graph.h"

namespace cloverlint
{
    inline constexpr auto native_poll = "cl::ThreadState::poll_safepoint";
    class SafepointAnalysis : public CallReachability
    {
    public:
        explicit SafepointAnalysis(
            const CallGraph &graph,
            std::span<const FunctionId> extra_seeds = {});
        bool may_safepoint(FunctionId id) const { return reaches_seed(id); }
    };
}  // namespace cloverlint
#endif
