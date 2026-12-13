#ifndef CL_CLOVERLINT_STALE_VALUE_ANALYSIS_H
#define CL_CLOVERLINT_STALE_VALUE_ANALYSIS_H

#include "call_graph.h"

#include <llvm/ADT/DenseMap.h>

namespace clang
{
    class CallExpr;
    class FunctionDecl;
}  // namespace clang

namespace cloverlint
{
    class SafepointAnalysis;
    using SafepointCalls = llvm::DenseMap<const clang::CallExpr *, FunctionId>;

    void collect_reference_requirements(clang::FunctionDecl &function,
                                        FunctionId id,
                                        const SafepointCalls &calls,
                                        CallGraph &graph);

    void check_function(clang::FunctionDecl &function,
                        const SafepointCalls &calls, const CallGraph &graph,
                        const SafepointAnalysis &analysis);
}  // namespace cloverlint
#endif
