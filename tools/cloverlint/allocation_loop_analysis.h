#ifndef CL_CLOVERLINT_ALLOCATION_LOOP_ANALYSIS_H
#define CL_CLOVERLINT_ALLOCATION_LOOP_ANALYSIS_H

#include "function_cfg.h"

namespace cloverlint
{
    class AllocationAnalysis : public CallReachability
    {
    public:
        explicit AllocationAnalysis(const CallGraph &graph);
        bool may_allocate(FunctionId id) const { return reaches_seed(id); }
    };

    void check_allocation_loops(clang::FunctionDecl &function,
                                const FunctionCFG &flow, const CallGraph &graph,
                                const AllocationAnalysis &analysis);
}  // namespace cloverlint
#endif
