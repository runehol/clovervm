#include "runner.h"

#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>

namespace cl::jit::differential
{
    namespace
    {
        void expect_borrowed(const Sequence &expected,
                             const TransferSequence &actual)
        {
            ASSERT_EQ(expected.size(), actual.size());
            for(size_t i = 0; i < expected.size(); ++i)
            {
                EXPECT_EQ(expected[i].size(), actual[i].size());
                EXPECT_EQ(expected[i].data(), actual[i].data());
            }
        }
    }  // namespace

    TEST(JitMaterializerRunner, SharedExampleUsesDistinctOriginalEdges)
    {
        std::ifstream file(
            "tests/materializer_differential/fixtures/example.json");
        ASSERT_TRUE(file);
        const auto fixture = parse_fixture(
            std::string(std::istreambuf_iterator<char>(file), {}));
        CompilationSession session{test::compiler_thread()};
        const auto input = build_input(session, fixture);
        ASSERT_TRUE(input.graph->is_published());
        EXPECT_EQ(IRLevel::MachineSSA, input.graph->ir_level());
        auto originals = input.graph->blocks();
        ASSERT_EQ(3u, originals.size());
        EXPECT_EQ(5u, input.instruction_ids.size());
        for(size_t i = 0; i < originals.size(); ++i)
        {
            const auto &source = fixture.blocks[i];
            const auto *block = originals[i];
            ASSERT_EQ(1u, block->parameter_ids().size());
            auto parameter = block->parameter_ids().front();
            EXPECT_FALSE(input.instruction_ids.contains(parameter));
            EXPECT_TRUE(input.schedule.before(parameter).empty());
            expect_borrowed(source.entry, input.schedule.entry(block));
            ASSERT_EQ(source.body.size() + 1, block->instruction_ids().size());
            for(size_t j = 0; j < source.body.size(); ++j)
            {
                auto instruction = block->instruction_at(j);
                EXPECT_EQ(InstructionKind::Const, instruction.kind());
                EXPECT_EQ(source.body[j].id,
                          input.instruction_ids.at(instruction.id()));
                expect_borrowed(source.body[j].before,
                                input.schedule.before(instruction.id()));
            }
            auto id = block->instruction_ids().back();
            EXPECT_EQ(source.terminator.id, input.instruction_ids.at(id));
            expect_borrowed(source.terminator.before,
                            input.schedule.before(id));
            expect_borrowed(source.terminator.exit, input.schedule.exit(block));
            auto edges = block->block_successor_edges();
            ASSERT_EQ(source.terminator.edges.size(), edges.size());
            for(size_t j = 0; j < edges.size(); ++j)
            {
                const auto *edge = edges[j];
                ASSERT_EQ(1u, edge->arguments().size());
                EXPECT_EQ(parameter,
                          edge->arguments().front().instruction_id());
                expect_borrowed(source.terminator.edges[j].transfers,
                                input.schedule.edge(edge));
            }
        }
        auto arms = originals[0]->block_successor_edges();
        EXPECT_NE(arms[0], arms[1]);
        EXPECT_EQ(originals[1], arms[0]->target());
        EXPECT_EQ(originals[1], arms[1]->target());
        EXPECT_EQ(originals[2],
                  originals[1]->block_successor_edges()[0]->target());
        auto branch =
            originals[0]->instruction_at(2).as<ConditionalBranchInstruction>();
        EXPECT_EQ(originals[0]->parameter_ids()[0],
                  branch.condition().instruction_id());
        auto terminal =
            originals[2]->instruction_at(0).as<BareReturnInstruction>();
        EXPECT_EQ(originals[2]->parameter_ids()[0],
                  terminal.return_value().instruction_id());

        auto [graph, overlay] = materialize_cfg(
            session, *input.graph, input.schedule, fixture.scratch);
        ASSERT_TRUE(graph->is_published());
        EXPECT_EQ(IRLevel::Machine, graph->ir_level());
        auto blocks = graph->blocks();
        ASSERT_EQ(4u, blocks.size());
        auto successors = blocks[0]->block_successor_edges();
        ASSERT_EQ(2u, successors.size());
        EXPECT_EQ(blocks[3], successors[0]->target());
        EXPECT_EQ(blocks[1], successors[1]->target());
        EXPECT_EQ(blocks[1], blocks[3]->block_successor_edges()[0]->target());
        ASSERT_EQ(7u, blocks[0]->instruction_ids().size());
        EXPECT_EQ(originals[0]->instruction_ids()[0],
                  blocks[0]->instruction_ids()[2]);
        EXPECT_EQ(originals[0]->instruction_ids()[1],
                  blocks[0]->instruction_ids()[5]);
        EXPECT_EQ(terminal.id(), blocks[2]->instruction_ids().back());
        for(size_t i = 0; i < 2; ++i)
        {
            auto rebuilt = blocks[i]->instruction_ids().back();
            auto original = originals[i]->instruction_ids().back();
            EXPECT_NE(original, rebuilt);
            EXPECT_EQ(original, overlay.original_id(rebuilt));
            EXPECT_EQ(fixture.blocks[i].terminator.id,
                      input.instruction_ids.at(overlay.original_id(rebuilt)));
        }
    }

    TEST(JitMaterializerRunner, SparseIdsAndCancelledSelfEdge)
    {
        const auto fixture = parse_fixture(R"({
          "version":1,
          "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
          "stack_slots":[],
          "blocks":[
            {"id":900,"entry":[],"body":[{"id":70,"before":[]}],
             "terminator":{"kind":"unconditional_branch","id":901,
               "before":[],"exit":[],"target":15,"transfers":[]}},
            {"id":15,"entry":[[["x1","x0"]]],"body":[],
             "terminator":{"kind":"unconditional_branch","id":13,
               "before":[[],[["x2","x1"]],[]],
               "exit":[[["v1","v2"],["v2","v1"]]],
               "target":15,"transfers":[[["v1","v2"],["v2","v1"]]]}}
          ]})");
        CompilationSession session{test::compiler_thread()};
        const auto input = build_input(session, fixture);
        auto originals = input.graph->blocks();
        ASSERT_EQ(2u, originals.size());
        auto *loop = originals[1];
        EXPECT_EQ(loop, originals[0]->block_successor_edges()[0]->target());
        auto *back = loop->block_successor_edges()[0];
        EXPECT_EQ(loop, back->target());
        EXPECT_EQ(70u, input.instruction_ids.at(
                           originals[0]->instruction_ids().front()));
        auto id = loop->instruction_ids().back();
        EXPECT_EQ(13u, input.instruction_ids.at(id));
        const auto &source = fixture.blocks[1];
        expect_borrowed(source.entry, input.schedule.entry(loop));
        expect_borrowed(source.terminator.before, input.schedule.before(id));
        expect_borrowed(source.terminator.exit, input.schedule.exit(loop));
        expect_borrowed(source.terminator.edges[0].transfers,
                        input.schedule.edge(back));

        auto [graph, overlay] = materialize_cfg(
            session, *input.graph, input.schedule, fixture.scratch);
        ASSERT_EQ(2u, graph->blocks().size());
        auto *rebuilt = graph->blocks()[1];
        ASSERT_EQ(3u, rebuilt->instruction_ids().size());
        for(size_t i = 0; i < 2; ++i)
        {
            auto move =
                rebuilt->instruction_at(i).as<RegisterMoveInstruction>();
            EXPECT_EQ(i + 1, move.destination().number());
            EXPECT_EQ(0u, move.source().number());
        }
        EXPECT_EQ(id, overlay.original_id(rebuilt->instruction_ids().back()));
        EXPECT_EQ(rebuilt, rebuilt->block_successor_edges()[0]->target());
    }
}  // namespace cl::jit::differential
