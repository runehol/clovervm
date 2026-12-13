#ifndef CL_CLOVERLINT_COLLECT_CALLS_H
#define CL_CLOVERLINT_COLLECT_CALLS_H

namespace clang::tooling
{
    class ClangTool;
}

namespace cloverlint
{
    class CallGraph;
    class SafepointAnalysis;
    int check_stale_values(clang::tooling::ClangTool &tool,
                           const CallGraph &graph,
                           const SafepointAnalysis &analysis);
    int inventory_indirect_calls(clang::tooling::ClangTool &tool);
    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph);
}  // namespace cloverlint
#endif
