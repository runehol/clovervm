#include "call_graph.h"
#include "collect_calls.h"
#include "safepoint_analysis.h"
#include "scanner_coverage.h"

#include <clang/Tooling/ArgumentsAdjusters.h>
#include <clang/Tooling/JSONCompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/raw_ostream.h>

#include <filesystem>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

int main(int argc, const char **argv)
{
    namespace cli = llvm::cl;
    namespace tooling = clang::tooling;
    cli::OptionCategory category("CloverLint options");
    cli::opt<std::string> build_dir(
        "p", cli::Required, cli::cat(category),
        cli::desc("Directory containing compile_commands.json"));
    cli::list<std::string> sources(cli::Positional, cli::cat(category),
                                   cli::desc("[source files...]"));
    cli::opt<bool> stale("stale-values", cli::cat(category),
                         cli::desc("Check stale values across safepoints"));
    cli::opt<bool> barriers("write-barriers", cli::cat(category),
                            cli::desc("Check stores to traced heap slots"));
    cli::opt<bool> scanner_coverage(
        "scanner-coverage", cli::cat(category),
        cli::desc("Check strong fields against registered fixed GC spans"));
    cli::opt<bool> indirect(
        "indirect-calls", cli::cat(category),
        cli::desc("Inventory indirect calls outside interpreter dispatch"));
    cli::opt<std::string> explain(
        "explain", cli::cat(category),
        cli::desc("Show shortest paths for a qualified function name"));
    cli::HideUnrelatedOptions(category);
    cli::ParseCommandLineOptions(argc, argv, "CloverLint GC checks\n");

    const bool defaults = !stale && !barriers && !scanner_coverage;
    if(!defaults && (indirect || !explain.empty()))
    {
        llvm::errs() << "clover-lint: check selectors cannot be combined with "
                        "--indirect-calls or --explain\n";
        return 1;
    }
    cloverlint::Selection enabled{.references = defaults || stale,
                                  .barriers = defaults || barriers};
    if(indirect && !explain.empty())
    {
        llvm::errs() << "clover-lint: --indirect-calls and --explain are "
                        "mutually exclusive\n";
        return 1;
    }

    // Require the requested database. Guessing flags could hide missing inputs.
    auto path =
        std::filesystem::path(build_dir.getValue()) / "compile_commands.json";
    std::string error;
    auto database = tooling::JSONCompilationDatabase::loadFromFile(
        path.string(), error, tooling::JSONCommandLineSyntax::AutoDetect);
    if(!database)
    {
        llvm::errs() << "clover-lint: " << path.string() << ": " << error
                     << '\n';
        return 1;
    }

    auto files = database->getAllFiles();
    std::unordered_set<std::string> filter;
    for(const auto &source: sources)
    {
        auto file =
            std::filesystem::absolute(source).lexically_normal().string();
        if(database->getCompileCommands(file).empty())
        {
            llvm::errs() << "clover-lint: no compile command for " << file
                         << '\n';
            return 1;
        }
        filter.insert(std::filesystem::weakly_canonical(file).string());
    }
    if(files.empty())
    {
        llvm::errs() << "clover-lint: empty compilation database\n";
        return 1;
    }
    auto resource_dir = tooling::getInsertArgumentAdjuster(
        "-resource-dir=" CLOVERLINT_RESOURCE_DIR,
        tooling::ArgumentInsertPosition::END);
    if(scanner_coverage)
    {
        std::vector<std::string> registry_sources;
        const bool use_source_filter = !enabled.any() && !filter.empty();
        for(const auto &file: files)
        {
            const auto path = std::filesystem::path(file);
            const bool selected =
                use_source_filter
                    ? filter.contains(
                          std::filesystem::weakly_canonical(path).string())
                    : path.filename() == "native_layout_descriptor.cpp" &&
                          path.parent_path().filename() == "memory";
            if(selected)
                registry_sources.push_back(file);
        }
        if(registry_sources.size() != 1)
        {
            llvm::errs()
                << "clover-lint: --scanner-coverage requires one native "
                   "layout registry translation unit in the database\n";
            return 1;
        }
        tooling::ClangTool registry_tool(*database, registry_sources);
        registry_tool.appendArgumentsAdjuster(resource_dir);
        const int status = cloverlint::check_scanner_coverage(registry_tool);
        if(status || !enabled.any())
            return status;
    }
    if(indirect && !filter.empty())
        files.assign(filter.begin(), filter.end());
    tooling::ClangTool tool(*database, files);
    tool.appendArgumentsAdjuster(resource_dir);
    if(indirect)
        return cloverlint::inventory_indirect_calls(tool);

    cloverlint::CallGraph graph;
    std::optional<cloverlint::SavedASTs> asts;
    if(explain.empty())
    {
        asts.emplace();
        if(!asts->valid())
            return 1;
    }
    if(int status =
           asts ? cloverlint::collect_indexed_calls(tool, graph, *asts, filter)
                : cloverlint::collect_calls(tool, graph))
        return status;
    cloverlint::SafepointAnalysis analysis(graph);
    if(enabled.references)
        for(cloverlint::FunctionId id = 0; id < graph.size(); ++id)
        {
            if(!analysis.may_safepoint(id) ||
               (!explain.empty() && graph.name(id) != explain.getValue()))
                continue;
            auto path = analysis.explain(id);
            if(path.empty() || (!filter.empty() &&
                                !filter.contains(path.front().location.file)))
                continue;
            llvm::outs() << graph.name(id) << " may reach a safepoint\n";
            if(!explain.empty())
            {
                for(const auto &edge: path)
                {
                    auto &loc = edge.location;
                    llvm::outs() << "  " << loc.file << ':' << loc.line << ':'
                                 << loc.column << " -> "
                                 << graph.name(edge.callee) << '\n';
                }
            }
        }
    if(!explain.empty())
        return 0;
    return cloverlint::check_saved_asts(*asts, graph, analysis, enabled);
}
