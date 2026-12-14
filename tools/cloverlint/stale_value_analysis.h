#ifndef CL_CLOVERLINT_STALE_VALUE_ANALYSIS_H
#define CL_CLOVERLINT_STALE_VALUE_ANALYSIS_H

#include "call_graph.h"

namespace clang
{
    class FunctionDecl;
}  // namespace clang

namespace cloverlint
{
    class SafepointAnalysis;
    struct FunctionCFG;

    void check_function(clang::FunctionDecl &function, const FunctionCFG &flow,
                        const CallGraph &graph,
                        const SafepointAnalysis &analysis);
}  // namespace cloverlint
#endif
