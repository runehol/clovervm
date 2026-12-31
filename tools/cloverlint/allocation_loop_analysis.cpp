#include "allocation_loop_analysis.h"
#include "safepoint_analysis.h"

#include <clang/AST/ASTContext.h>
#include <llvm/ADT/SCCIterator.h>
#include <llvm/ADT/SmallVector.h>
#include <vector>

namespace cloverlint
{
    AllocationAnalysis::AllocationAnalysis(const CallGraph &graph)
        : CallReachability(graph, [](const std::string &name) {
              return name == "cl::YoungBumpAllocator::allocate" ||
                     name == "cl::StableHeap::allocate";
          })
    {
    }

    namespace
    {
        struct Node
        {
            llvm::SmallVector<Node *, 2> successors;
            llvm::SmallVector<const clang::Expr *, 1> allocations;
            bool polls = false;
        };

        struct Edges
        {
            using NodeRef = Node *;
            using ChildIteratorType = Node **;
            static Node *getEntryNode(Node *root) { return root; }
            static Node **child_begin(Node *n) { return n->successors.begin(); }
            static Node **child_end(Node *n) { return n->successors.end(); }
        };
    }  // namespace

    void check_allocation_loops(clang::FunctionDecl &function,
                                const FunctionCFG &flow, const CallGraph &graph,
                                const AllocationAnalysis &analysis)
    {
        if(flow.loop_calls.empty())
            return;
        std::vector<Node> nodes(flow.cfg->getNumBlockIDs());
        for(auto *block: flow.reachable)
        {
            Node &node = nodes[block->getBlockID()];
            for(const auto &element: *block)
            {
                auto *expr = llvm::dyn_cast_or_null<clang::Expr>(
                    flow.statement(element));
                if(!expr)
                    continue;
                auto it = flow.loop_calls.find(expr);
                if(it == flow.loop_calls.end())
                    continue;
                if(graph.name(it->second) == native_poll)
                    node.polls = true;
                else
                    node.allocations.push_back(expr);
            }
        }

        // A cycle through a poll block cannot repeat without polling. Start
        // from every reachable block so cuts don't hide downstream loops.
        Node root;
        for(auto *block: flow.reachable)
        {
            Node &node = nodes[block->getBlockID()];
            if(node.polls || block->hasNoReturnElement())
                continue;
            root.successors.push_back(&node);
            for(const clang::CFGBlock *succ: block->succs())
                if(succ && !nodes[succ->getBlockID()].polls)
                    node.successors.push_back(&nodes[succ->getBlockID()]);
        }

        auto &diagnostics = function.getASTContext().getDiagnostics();
        using Components = llvm::scc_iterator<Node *, Edges>;
        for(auto it = Components::begin(&root); !it.isAtEnd(); ++it)
        {
            if(!it.hasCycle())
                continue;
            for(const Node *node: *it)
                for(const auto *expr: node->allocations)
                {
                    FunctionId callee = flow.loop_calls.lookup(expr);
                    std::string chain = graph.name(callee);
                    for(const auto &edge: analysis.explain(callee))
                        chain += " -> " + graph.name(edge.callee);
                    auto warning = diagnostics.getCustomDiagID(
                        clang::DiagnosticsEngine::Warning,
                        "managed allocation may repeat without a safepoint "
                        "poll [allocation-loops]");
                    auto note = diagnostics.getCustomDiagID(
                        clang::DiagnosticsEngine::Note, "allocation path: %0");
                    diagnostics.Report(expr->getExprLoc(), warning);
                    diagnostics.Report(expr->getExprLoc(), note) << chain;
                }
        }
    }
}  // namespace cloverlint
