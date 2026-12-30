#include "safepoint_analysis.h"

namespace cloverlint
{
    SafepointAnalysis::SafepointAnalysis(
        const CallGraph &graph, std::span<const FunctionId> extra_seeds)
        : CallReachability(
              graph,
              [](const std::string &name) {
                  return name == "cl::run_interpreter" || name == native_poll;
              },
              extra_seeds)
    {
    }
}  // namespace cloverlint
