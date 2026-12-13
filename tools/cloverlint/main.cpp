#include <clang/Frontend/FrontendActions.h>
#include <clang/Tooling/ArgumentsAdjusters.h>
#include <clang/Tooling/JSONCompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/raw_ostream.h>

#include <filesystem>
#include <string>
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
    cli::HideUnrelatedOptions(category);
    cli::ParseCommandLineOptions(argc, argv, "CloverLint syntax check\n");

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

    auto files = sources.empty()
                     ? database->getAllFiles()
                     : std::vector<std::string>(sources.begin(), sources.end());
    if(files.empty())
    {
        llvm::errs() << "clover-lint: empty compilation database\n";
        return 1;
    }
    tooling::ClangTool tool(*database, files);
    tool.appendArgumentsAdjuster(tooling::getInsertArgumentAdjuster(
        "-resource-dir=" CLOVERLINT_RESOURCE_DIR,
        tooling::ArgumentInsertPosition::END));
    return tool.run(
        tooling::newFrontendActionFactory<clang::SyntaxOnlyAction>().get());
}
