#include "call_graph.h"
#include "safepoint_analysis.h"

#include <gtest/gtest.h>

namespace cloverlint
{
    TEST(CallGraph, JoinsRedeclarationsButDistinguishesOverloads)
    {
        CallGraph graph;
        auto id = graph.add_function("first", "lookup");
        EXPECT_EQ(id, graph.add_function("first", "lookup"));
        EXPECT_NE(id, graph.add_function("second", "lookup"));
    }

    TEST(SafepointAnalysis, RecursiveCallsKeepShortestWitness)
    {
        CallGraph graph;
        auto seed = graph.add_function("entry", "cl::run_interpreter");
        auto a = graph.add_function("a", "a");
        auto b = graph.add_function("b", "b");
        auto c = graph.add_function("c", "c");
        graph.add_call({a, b, {"caller.cpp", 1, 1}});
        graph.add_call({b, a, {"caller.cpp", 2, 1}});
        graph.add_call({b, seed, {"caller.cpp", 3, 1}});
        graph.add_call({c, a, {"caller.cpp", 4, 1}});
        graph.add_call({c, seed, {"caller.cpp", 5, 1}});

        SafepointAnalysis analysis(graph);
        EXPECT_TRUE(analysis.may_safepoint(seed));
        EXPECT_TRUE(analysis.explain(seed).empty());
        auto path = analysis.explain(a);
        ASSERT_EQ(2u, path.size());
        EXPECT_EQ(b, path[0].callee);
        EXPECT_EQ(seed, path[1].callee);
        auto shortest = analysis.explain(c);
        ASSERT_EQ(1u, shortest.size());
        EXPECT_EQ(5u, shortest.front().location.line);
    }

    TEST(SafepointAnalysis, RecursionWithoutSeedIsSafe)
    {
        CallGraph graph;
        auto id = graph.add_function("other", "other::run_interpreter");
        graph.add_call({id, id, {}});
        SafepointAnalysis analysis(graph);
        EXPECT_FALSE(analysis.may_safepoint(id));
        EXPECT_TRUE(analysis.explain(id).empty());
    }

    TEST(SafepointAnalysis, RecursiveForwardingCannotProveFreshness)
    {
        CallGraph graph;
        auto seed = graph.add_function("entry", "cl::run_interpreter");
        auto a = graph.add_function("a", "a");
        auto b = graph.add_function("b", "b");
        graph.add_call({a, b, {}});
        graph.add_call({b, a, {}});
        graph.add_call({b, seed, {}});
        graph.requirements({a, 0}).calls.push_back({b, 1});
        graph.requirements({b, 1}).calls.push_back({a, 0});

        SafepointAnalysis analysis(graph);
        EXPECT_TRUE(analysis.may_safepoint(a));
        EXPECT_FALSE(analysis.preserves_freshness(a, 0));
        EXPECT_FALSE(analysis.preserves_freshness(b, 1));
    }
}  // namespace cloverlint
