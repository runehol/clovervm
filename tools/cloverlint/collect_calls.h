#ifndef CL_CLOVERLINT_COLLECT_CALLS_H
#define CL_CLOVERLINT_COLLECT_CALLS_H

#include "call_graph.h"
#include "write_barrier_analysis.h"

#include <clang/AST/DeclID.h>
#include <string>
#include <unordered_set>
#include <vector>

namespace clang::tooling
{
    class ClangTool;
}

namespace cloverlint
{
    struct Selection
    {
        bool references = false;
        bool barriers = false;
        bool loops = false;
        bool any() const { return references || barriers || loops; }
    };

    struct Candidates
    {
        StoreCandidates stores;
        bool loop = false;
    };

    struct IndexedDefinition
    {
        FunctionId function;
        clang::LocalDeclID decl;
        Candidates candidates;
    };

    struct SavedTranslationUnit
    {
        std::string path;
        std::vector<IndexedDefinition> definitions;
        size_t uncompressed_size = 0;
    };

    class SavedASTs
    {
    public:
        SavedASTs();
        ~SavedASTs();
        SavedASTs(const SavedASTs &) = delete;
        SavedASTs &operator=(const SavedASTs &) = delete;
        bool valid() const { return !directory.empty(); }

        std::string directory;
        std::vector<SavedTranslationUnit> units;
    };
    class SafepointAnalysis;
    int inventory_indirect_calls(clang::tooling::ClangTool &tool);
    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph);
    int collect_indexed_calls(clang::tooling::ClangTool &tool, CallGraph &graph,
                              SavedASTs &asts,
                              const std::unordered_set<std::string> &filter);
    int check_saved_asts(const SavedASTs &asts, const CallGraph &graph,
                         const SafepointAnalysis &analysis, Selection enabled);
}  // namespace cloverlint
#endif
