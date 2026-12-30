#include "collect_calls.h"
#include "allocation_loop_analysis.h"
#include "call_graph.h"
#include "function_cfg.h"
#include "safepoint_analysis.h"
#include "stale_value_analysis.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Serialization/ASTReader.h>
#include <clang/Serialization/ASTWriter.h>
#include <clang/Serialization/PCHContainerOperations.h>
#include <llvm/Support/Compression.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>

#include <algorithm>
#include <clang/Basic/SourceManager.h>
#include <clang/Tooling/Tooling.h>
#include <filesystem>
#include <llvm/ADT/DenseMap.h>

#include <llvm/Support/raw_ostream.h>

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace cloverlint
{
    namespace
    {
        struct Definition
        {
            FunctionId id;
            const clang::FunctionDecl *decl;
            Candidates candidates;
        };

        struct Collect
        {
            CallGraph &graph;
            std::vector<Definition> *definitions = nullptr;
            std::optional<FunctionId> function(std::string key,
                                               const clang::FunctionDecl *decl)
            {
                return graph.add_function(std::move(key),
                                          decl->getQualifiedNameAsString());
            }
        };

        struct Check
        {
            const CallGraph &graph;
            const SafepointAnalysis &analysis;
            const SafepointAnalysis &barrier_analysis;
            const std::optional<AllocationAnalysis> &allocations;

            std::optional<FunctionId> function(const std::string &key,
                                               const clang::FunctionDecl *)
            {
                return graph.find_function(key);
            }
        };

        using InventoryRow =
            std::tuple<std::string, unsigned, unsigned, std::string,
                       std::string, std::string, std::string>;

        struct Inventory
        {
            std::set<InventoryRow> &rows;
            clang::QualType dispatch_type;

            void record(SourceLocation loc, const clang::FunctionDecl *caller,
                        const clang::CallExpr *call,
                        const clang::FunctionDecl *method)
            {
                using namespace clang;
                auto *callee = call->getCallee()->IgnoreParenImpCasts();
                // Unresolved expressions in template constraints have no
                // runtime target, even inside an instantiated declaration.
                if(callee->isTypeDependent())
                    return;
                auto type = method ? method->getType() : callee->getType();
                auto *member = llvm::dyn_cast<MemberExpr>(callee);
                if(loc.file.ends_with("/src/runtime/interpreter.cpp"))
                {
                    if(!dispatch_type.isNull() &&
                       type.getCanonicalType() == dispatch_type)
                        return;
                    if(member)
                    {
                        auto name =
                            member->getMemberDecl()->getQualifiedNameAsString();
                        if(name.starts_with("cl::TrustedHandler::") ||
                           name.starts_with("cl::NativeFunctionTarget::"))
                            return;
                    }
                }

                std::string kind = "expression";
                std::string target;
                if(method)
                {
                    kind = "virtual";
                    target = method->getQualifiedNameAsString();
                }
                else if(member)
                {
                    kind = "field";
                    target =
                        member->getMemberDecl()->getQualifiedNameAsString();
                }
                else if(auto *op = llvm::dyn_cast<BinaryOperator>(callee);
                        op && op->isPtrMemOp())
                {
                    kind = "member-pointer";
                    auto *pointer = op->getRHS()->IgnoreParenImpCasts();
                    type = pointer->getType();
                    llvm::raw_string_ostream out(target);
                    pointer->printPretty(
                        out, nullptr,
                        caller->getASTContext().getPrintingPolicy());
                }
                else if(auto *ref = llvm::dyn_cast<DeclRefExpr>(callee))
                {
                    kind = llvm::isa<ParmVarDecl>(ref->getDecl()) ? "parameter"
                                                                  : "variable";
                    target = ref->getDecl()->getNameAsString();
                }
                else
                {
                    if(llvm::isa<ArraySubscriptExpr>(callee))
                        kind = "table";
                    llvm::raw_string_ostream out(target);
                    callee->printPretty(
                        out, nullptr,
                        caller->getASTContext().getPrintingPolicy());
                }
                rows.emplace(loc.file, loc.line, loc.column,
                             caller->getQualifiedNameAsString(), kind, target,
                             type.getCanonicalType().getAsString());
            }
        };

        template <class Pass>
        class CallGraphVisitor
            : public clang::RecursiveASTVisitor<CallGraphVisitor<Pass>>
        {
            using Base = clang::RecursiveASTVisitor<CallGraphVisitor<Pass>>;
            Pass &pass_;
            clang::SourceManager &sources_;
            clang::ASTNameGenerator names_;
            llvm::DenseMap<const clang::FunctionDecl *,
                           std::optional<FunctionId>>
                ids_;

            // A compile command may spell its input relative to its own
            // working directory. Match diagnostics against the actual file.
            std::string filename(clang::SourceLocation loc) const
            {
                if(auto file =
                       sources_.getFileEntryRefForID(sources_.getFileID(loc)))
                {
                    auto path = file->getFileEntry().tryGetRealPathName();
                    if(!path.empty())
                        return path.str();
                }
                return sources_.getFilename(loc).str();
            }

            std::optional<FunctionId> function(const clang::FunctionDecl *decl)
            {
                decl = decl->getCanonicalDecl();
                auto [it, inserted] = ids_.try_emplace(decl);
                if(inserted)
                {
                    std::string key = names_.getName(decl);
                    if(!decl->isExternallyVisible())
                    {
                        auto start = sources_.getLocForStartOfFile(
                            sources_.getMainFileID());
                        key = filename(start) + ":" + key;
                    }
                    it->second = pass_.function(std::move(key), decl);
                }
                return it->second;
            }

        public:
            CallGraphVisitor(Pass &pass, clang::ASTContext &context)
                : pass_(pass), sources_(context.getSourceManager()),
                  names_(context)
            {
            }

            bool shouldVisitTemplateInstantiations() const { return true; }
            // Attribute lambda bodies to their call operators, not the
            // enclosing function that creates the closure.
            bool shouldVisitImplicitCode() const { return true; }

            bool TraverseDecl(clang::Decl *decl)
            {
                if constexpr(std::is_same_v<Pass, Inventory>)
                    if(auto *alias =
                           llvm::dyn_cast_or_null<clang::TypedefNameDecl>(decl);
                       alias && alias->getName() == "DispatchTableEntry" &&
                       alias->getQualifiedNameAsString() ==
                           "cl::DispatchTableEntry")
                        pass_.dispatch_type =
                            alias->getUnderlyingType().getCanonicalType();
                auto *fn = llvm::dyn_cast_or_null<clang::FunctionDecl>(decl);
                if(!fn)
                    return Base::TraverseDecl(decl);
                if(fn->isDependentContext() ||
                   !fn->doesThisDeclarationHaveABody() ||
                   sources_.isInSystemHeader(fn->getLocation()))
                    return true;
                if constexpr(std::is_same_v<Pass, Inventory>)
                    process(*fn, std::nullopt);
                else if constexpr(std::is_same_v<Pass, Collect>)
                {
                    auto id = function(fn);
                    auto candidates = process(*fn, id);
                    if(pass_.definitions)
                        pass_.definitions->push_back({*id, fn, candidates});
                }
                // Still visit nested declarations, including lambda call
                // operators.
                return Base::TraverseDecl(fn);
            }

            Candidates process(clang::FunctionDecl &fn,
                               std::optional<FunctionId> caller,
                               Selection selected = {})
            {
                Candidates candidates;
                FunctionCFG flow(fn);
                if(!flow.cfg)
                {
                    auto &diagnostics = fn.getASTContext().getDiagnostics();
                    auto id = diagnostics.getCustomDiagID(
                        clang::DiagnosticsEngine::Error,
                        "CloverLint could not build control flow for %0");
                    diagnostics.Report(fn.getLocation(), id) << &fn;
                    return {};
                }
                for(auto *block: flow.reachable)
                {
                    if constexpr(std::is_same_v<Pass, Collect>)
                        if(pass_.definitions && !candidates.loop)
                            candidates.loop =
                                block->getLoopTarget() ||
                                llvm::isa_and_nonnull<
                                    clang::ForStmt, clang::CXXForRangeStmt,
                                    clang::DoStmt, clang::WhileStmt,
                                    clang::GotoStmt, clang::IndirectGotoStmt>(
                                    block->getTerminatorStmt());
                    for(const auto &element: *block)
                        if(auto *stmt = flow.statement(element))
                        {
                            if constexpr(std::is_same_v<Pass, Collect>)
                                if(pass_.definitions)
                                    candidates.stores.observe(stmt);
                            if(auto site = call_site(stmt))
                                record(fn, caller, flow, *site, selected);
                        }
                }
                if constexpr(std::is_same_v<Pass, Check>)
                {
                    if(selected.loops)
                        check_allocation_loops(fn, flow, pass_.graph,
                                               *pass_.allocations);
                    if(selected.references && !flow.calls.empty())
                        check_function(fn, flow, pass_.graph, pass_.analysis);
                    if(selected.barriers)
                        check_write_barriers(fn, flow);
                }
                return candidates;
            }

            void record(const clang::FunctionDecl &fn,
                        std::optional<FunctionId> caller, FunctionCFG &flow,
                        CallSite site, Selection selected)
            {
                const auto *callee = site.callee;
                if(callee && callee->isDependentContext())
                    return;
                auto *call = llvm::dyn_cast<clang::CallExpr>(site.expr);
                auto *method =
                    llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
                bool indirect = !callee;
                if(call && method && method->isVirtual())
                {
                    auto *member = llvm::dyn_cast<clang::MemberExpr>(
                        call->getCallee()->IgnoreParenImpCasts());
                    indirect = !member || !member->hasQualifier();
                }
                auto location = [&] {
                    auto loc =
                        sources_.getExpansionLoc(site.expr->getExprLoc());
                    return SourceLocation{
                        filename(loc), sources_.getSpellingLineNumber(loc),
                        sources_.getSpellingColumnNumber(loc)};
                };
                if constexpr(std::is_same_v<Pass, Inventory>)
                {
                    if(indirect && call)
                        pass_.record(location(), &fn, call, method);
                }
                else
                {
                    // The arguments of a noreturn call still have CFG elements.
                    if(indirect)
                    {
                        if constexpr(std::is_same_v<Pass, Collect>)
                            pass_.graph.mark_indirect(*caller);
                        else
                            flow.barrier_safepoints.insert(site.expr);
                        return;
                    }
                    if(callee->isNoReturn())
                        return;
                    auto id = function(callee);
                    if(!id)
                        return;
                    if constexpr(std::is_same_v<Pass, Check>)
                    {
                        if(selected.loops &&
                           (pass_.allocations->may_allocate(*id) ||
                            pass_.graph.name(*id) == native_poll))
                            flow.loop_calls.try_emplace(site.expr, *id);
                        if(pass_.barrier_analysis.may_safepoint(*id))
                            flow.barrier_safepoints.insert(site.expr);
                        if(!pass_.analysis.may_safepoint(*id))
                            return;
                    }
                    if(flow.calls.try_emplace(site.expr, *id).second)
                    {
                        if constexpr(std::is_same_v<Pass, Collect>)
                            pass_.graph.add_call({*caller, *id, location()});
                    }
                }
            }
        };

        template <class Pass> struct Consumer : clang::ASTConsumer
        {
            explicit Consumer(Pass pass) : pass(std::move(pass)) {}
            void HandleTranslationUnit(clang::ASTContext &context) override
            {
                if(context.getDiagnostics().hasErrorOccurred())
                    return;
                CallGraphVisitor<Pass> visitor(pass, context);
                visitor.TraverseDecl(context.getTranslationUnitDecl());
            }
            Pass pass;
        };

        // Clang uses the PCH writer for a complete serialized translation unit.
        // The resulting file is reopened as an AST, never included as a header.
        class IndexedConsumer final : public clang::PCHGenerator
        {
        public:
            IndexedConsumer(clang::CompilerInstance &ci, std::string path,
                            CallGraph &graph, SavedASTs &asts)
                : PCHGenerator(ci.getPreprocessor(), ci.getModuleCache(), path,
                               "", std::make_shared<clang::PCHBuffer>(),
                               ci.getCodeGenOpts(), {}),
                  path_(std::move(path)), graph_(graph), asts_(asts)
            {
            }

            void HandleTranslationUnit(clang::ASTContext &context) override
            {
                std::vector<Definition> definitions;
                Consumer<Collect>(Collect{graph_, &definitions})
                    .HandleTranslationUnit(context);
                if(definitions.empty() ||
                   context.getDiagnostics().hasErrorOccurred())
                    return;
                PCHGenerator::HandleTranslationUnit(context);
                auto report = [&](llvm::StringRef message) {
                    auto &diag = context.getDiagnostics();
                    auto id = diag.getCustomDiagID(
                        clang::DiagnosticsEngine::Error,
                        "could not save analysis AST %0: %1");
                    diag.Report(id) << path_ << message;
                };
                if(!hasEmittedPCH())
                {
                    report("Clang did not serialize the translation unit");
                    return;
                }
                SavedTranslationUnit unit{path_, {}};
                for(auto [id, decl, candidates]: definitions)
                {
                    if(!getWriter().wasDeclEmitted(decl))
                    {
                        report("a function definition was omitted");
                        return;
                    }
                    unit.definitions.push_back(
                        {id, getWriter().getDeclID(decl), candidates});
                }
                llvm::ArrayRef<uint8_t> bytes(
                    reinterpret_cast<const uint8_t *>(getPCH().data()),
                    getPCH().size());
                llvm::SmallVector<uint8_t, 0> compressed;
                if(llvm::compression::zstd::isAvailable())
                {
                    llvm::compression::zstd::compress(
                        bytes, compressed,
                        llvm::compression::zstd::BestSpeedCompression);
                    if(compressed.size() < bytes.size())
                    {
                        unit.uncompressed_size = bytes.size();
                        bytes = compressed;
                    }
                }
                std::error_code error;
                llvm::raw_fd_ostream out(path_, error, llvm::sys::fs::OF_None);
                if(!error)
                {
                    out.write(reinterpret_cast<const char *>(bytes.data()),
                              bytes.size());
                    out.close();
                    error = out.error();
                    out.clear_error();
                }
                if(error)
                {
                    report(error.message());
                    return;
                }
                asts_.units.push_back(std::move(unit));
            }

        private:
            std::string path_;
            CallGraph &graph_;
            SavedASTs &asts_;
        };

        class IndexedAction final : public clang::ASTFrontendAction
        {
        public:
            IndexedAction(CallGraph &graph, SavedASTs &asts,
                          const std::unordered_set<std::string> &filter)
                : graph_(graph), asts_(asts), filter_(filter)
            {
            }

            std::unique_ptr<clang::ASTConsumer>
            CreateASTConsumer(clang::CompilerInstance &ci,
                              llvm::StringRef source) override
            {
                if(!filter_.empty())
                {
                    // Resolve relative inputs against the compilation command.
                    auto &fs = ci.getFileManager().getVirtualFileSystem();
                    llvm::SmallString<256> absolute(source);
                    if(auto error = fs.makeAbsolute(absolute))
                    {
                        auto &diag = ci.getDiagnostics();
                        auto id = diag.getCustomDiagID(
                            clang::DiagnosticsEngine::Error,
                            "could not resolve translation unit %0: %1");
                        diag.Report(id) << source << error.message();
                        return nullptr;
                    }
                    if(!filter_.contains(std::filesystem::weakly_canonical(
                                             absolute.str().str())
                                             .string()))
                        return std::make_unique<Consumer<Collect>>(
                            Collect{graph_});
                }
                auto path = asts_.directory + "/" +
                            std::to_string(asts_.units.size()) + ".ast";
                return std::make_unique<IndexedConsumer>(ci, std::move(path),
                                                         graph_, asts_);
            }

        private:
            CallGraph &graph_;
            SavedASTs &asts_;
            const std::unordered_set<std::string> &filter_;
        };

        class IndexedActionFactory final
            : public clang::tooling::FrontendActionFactory
        {
        public:
            IndexedActionFactory(CallGraph &graph, SavedASTs &asts,
                                 const std::unordered_set<std::string> &filter)
                : graph_(graph), asts_(asts), filter_(filter)
            {
            }
            std::unique_ptr<clang::FrontendAction> create() override
            {
                return std::make_unique<IndexedAction>(graph_, asts_, filter_);
            }

        private:
            CallGraph &graph_;
            SavedASTs &asts_;
            const std::unordered_set<std::string> &filter_;
        };

        template <class Pass> struct Factory
        {
            Pass pass;
            std::unique_ptr<clang::ASTConsumer> newASTConsumer()
            {
                return std::make_unique<Consumer<Pass>>(pass);
            }
        };
    }  // namespace

    int inventory_indirect_calls(clang::tooling::ClangTool &tool)
    {
        std::set<InventoryRow> rows;
        Factory factory{Inventory{rows, {}}};
        int status =
            tool.run(clang::tooling::newFrontendActionFactory(&factory).get());
        if(status)
            llvm::errs() << "clover-lint: incomplete indirect call inventory\n";
        for(const auto &[file, line, column, caller, kind, target, signature]:
            rows)
            llvm::outs() << file << ':' << line << ':' << column << '\t'
                         << caller << '\t' << kind << '\t' << target << '\t'
                         << signature << '\n';
        return status;
    }

    int collect_calls(clang::tooling::ClangTool &tool, CallGraph &graph)
    {
        Factory factory{Collect{graph}};
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }

    SavedASTs::SavedASTs()
    {
        llvm::SmallString<256> path;
        if(auto error =
               llvm::sys::fs::createUniqueDirectory("clover-lint", path))
            llvm::errs() << "clover-lint: could not create AST directory: "
                         << error.message() << '\n';
        else
            directory = path.str().str();
    }

    SavedASTs::~SavedASTs()
    {
        if(!directory.empty())
            if(auto error = llvm::sys::fs::remove_directories(directory))
                llvm::errs() << "clover-lint: could not remove AST directory: "
                             << error.message() << '\n';
    }

    int collect_indexed_calls(clang::tooling::ClangTool &tool, CallGraph &graph,
                              SavedASTs &asts,
                              const std::unordered_set<std::string> &filter)
    {
        IndexedActionFactory factory(graph, asts, filter);
        return tool.run(&factory);
    }

    static llvm::Expected<llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>>
    ast_filesystem(const SavedTranslationUnit &unit)
    {
        auto disk = llvm::vfs::getRealFileSystem();
        if(!unit.uncompressed_size)
            return disk;
        auto stored = llvm::MemoryBuffer::getFile(unit.path);
        if(!stored)
            return llvm::errorCodeToError(stored.getError());
        llvm::ArrayRef<uint8_t> bytes(
            reinterpret_cast<const uint8_t *>((*stored)->getBufferStart()),
            (*stored)->getBufferSize());
        auto buffer = llvm::WritableMemoryBuffer::getNewUninitMemBuffer(
            unit.uncompressed_size, unit.path);
        if(!buffer)
            return llvm::createStringError("could not allocate the AST buffer");
        auto size = unit.uncompressed_size;
        if(auto error = llvm::compression::zstd::decompress(
               bytes, reinterpret_cast<uint8_t *>(buffer->getBufferStart()),
               size))
            return std::move(error);
        if(size != unit.uncompressed_size)
            return llvm::createStringError("unexpected decompressed AST size");
        auto memory =
            llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
        if(!memory->addFile(unit.path, 0, std::move(buffer)))
            return llvm::createStringError(
                "could not add AST buffer to the filesystem");
        auto overlay =
            llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(disk);
        overlay->pushOverlay(memory);
        return llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>(
            std::move(overlay));
    }

    int check_saved_asts(const SavedASTs &asts, const CallGraph &graph,
                         const SafepointAnalysis &analysis, Selection enabled)
    {
        // Until reference validity adopts indirect calls, only the store
        // analysis propagates them through the direct call graph.
        SafepointAnalysis barriers(graph, graph.indirect_callers());
        std::optional<AllocationAnalysis> allocations;
        if(enabled.loops)
            allocations.emplace(graph);
        clang::PCHContainerOperations ops;
        for(auto &unit: asts.units)
        {
            auto select = [&](const IndexedDefinition &entry) {
                return Selection{
                    .references = enabled.references &&
                                  analysis.may_safepoint(entry.function),
                    .barriers =
                        enabled.barriers && entry.candidates.stores.any(),
                    .loops = enabled.loops && entry.candidates.loop &&
                             allocations->may_allocate(entry.function)};
            };
            if(std::ranges::none_of(unit.definitions, &Selection::any, select))
                continue;
            auto fs = ast_filesystem(unit);
            if(!fs)
            {
                llvm::errs() << "clover-lint: could not open " << unit.path
                             << ": " << llvm::toString(fs.takeError()) << '\n';
                return 1;
            }
            auto options = std::make_shared<clang::DiagnosticOptions>();
            auto diagnostics =
                clang::CompilerInstance::createDiagnostics(**fs, *options);
            auto ast = clang::ASTUnit::LoadFromASTFile(
                unit.path, ops.getRawReader(), clang::ASTUnit::LoadASTOnly, *fs,
                options, diagnostics, clang::FileSystemOptions(),
                clang::HeaderSearchOptions());
            if(!ast)
            {
                llvm::errs()
                    << "clover-lint: could not reload " << unit.path << '\n';
                return 1;
            }
            auto reader = ast->getASTReader();
            auto &module = reader->getModuleManager().getPrimaryModule();
            auto &context = ast->getASTContext();
            diagnostics->getClient()->BeginSourceFile(context.getLangOpts(),
                                                      &ast->getPreprocessor());
            Check pass{graph, analysis, barriers, allocations};
            CallGraphVisitor<Check> visitor(pass, context);
            bool complete = true;
            for(const auto &entry: unit.definitions)
            {
                auto selected = select(entry);
                if(!selected.any())
                    continue;
                auto *decl = reader->GetLocalDeclAs<clang::FunctionDecl>(
                    module, entry.decl);
                if(!decl || !decl->doesThisDeclarationHaveABody())
                {
                    llvm::errs()
                        << "clover-lint: could not reload definition of "
                        << graph.name(entry.function) << '\n';
                    complete = false;
                    break;
                }
                visitor.process(*decl, entry.function, selected);
            }
            diagnostics->getClient()->EndSourceFile();
            if(!complete || diagnostics->hasErrorOccurred())
                return 1;
        }
        return 0;
    }
}  // namespace cloverlint
