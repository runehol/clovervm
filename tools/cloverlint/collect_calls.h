#ifndef CL_CLOVERLINT_COLLECT_CALLS_H
#define CL_CLOVERLINT_COLLECT_CALLS_H

namespace clang::tooling
{
    class ClangTool;
}

namespace cloverlint
{
    class CallGraph;
    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph);
}  // namespace cloverlint
#endif
