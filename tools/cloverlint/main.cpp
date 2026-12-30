#include "call_graph.h"
#include "collect_calls.h"
#include "safepoint_analysis.h"
#include "scanner_coverage.h"

#include <clang-tidy/GlobList.h>
#include <clang/Tooling/ArgumentsAdjusters.h>
#include <clang/Tooling/JSONCompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/StringExtras.h>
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
        "p", cli::cat(category),
        cli::desc("Directory containing compile_commands.json"));
    cli::list<std::string> sources(cli::Positional, cli::cat(category),
                                   cli::desc("[source files...]"));
    cli::list<std::string> checks(
        "checks", cli::cat(category),
        cli::desc("Comma-separated check globs applied in order (default: *). "
                  "Prefix a glob with '-' to disable matches"));
    cli::opt<bool> list_checks("list-checks", cli::cat(category),
                               cli::desc("List the enabled checks and exit"));
    cli::opt<bool> indirect(
        "indirect-calls", cli::cat(category),
        cli::desc("Inventory indirect calls outside interpreter dispatch"));
    cli::opt<std::string> explain(
        "explain", cli::cat(category),
        cli::desc("Show shortest paths for a qualified function name"));
    cli::HideUnrelatedOptions(category);
    cli::ParseCommandLineOptions(argc, argv, "CloverLint GC checks\n");

    const bool inspecting = indirect || !explain.empty();
    if(inspecting && (!checks.empty() || list_checks))
    {
        llvm::errs() << "clover-lint: --checks and --list-checks cannot be "
                        "combined with "
                        "--indirect-calls or --explain\n";
        return 1;
    }
    if(indirect && !explain.empty())
    {
        llvm::errs() << "clover-lint: --indirect-calls and --explain are "
                        "mutually exclusive\n";
        return 1;
    }

    constexpr auto scanner_name = "scanner-coverage";
    constexpr auto references_name = "stale-values";
    constexpr auto loops_name = "allocation-loops";
    constexpr auto barriers_name = "write-barriers";
    const auto patterns = "*," + llvm::join(checks, ",");
    const clang::tidy::GlobList selected(patterns);
    if(list_checks)
    {
        llvm::outs() << "Enabled checks:\n";
        for(const auto *name:
            {scanner_name, references_name, barriers_name, loops_name})
            if(selected.contains(name))
                llvm::outs() << "    " << name << '\n';
        return 0;
    }
    const cloverlint::Selection enabled{
        .references = !inspecting && selected.contains(references_name),
        .barriers = !inspecting && selected.contains(barriers_name),
        .loops = !inspecting && selected.contains(loops_name)};
    const bool scanner_coverage =
        !inspecting && selected.contains(scanner_name);
    if(!inspecting && !enabled.any() && !scanner_coverage)
    {
        llvm::errs() << "clover-lint: no checks enabled\n";
        return 1;
    }
    if(build_dir.empty())
    {
        llvm::errs()
            << "clover-lint: -p is required to locate compile_commands.json\n";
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
        for(const auto &file: files)
        {
            const auto path = std::filesystem::path(file);
            if(path.filename() == "native_layout_descriptor.cpp" &&
               path.parent_path().filename() == "memory")
                registry_sources.push_back(file);
        }
        if(registry_sources.size() != 1)
        {
            llvm::errs()
                << "clover-lint: scanner-coverage requires one native "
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
    if(enabled.references || !explain.empty())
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
