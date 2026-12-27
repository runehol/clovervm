#include "runner.h"

#include "test_helpers.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit::differential
{
    namespace
    {
        void expect_borrowed(const Sequence &expected,
                             const TransferSequence &actual)
        {
            ASSERT_EQ(expected.size(), actual.size());
            for(size_t i = 0; i < expected.size(); ++i)
                EXPECT_EQ(&expected[i], &actual[i].get());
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
            expect_borrowed(source.entry, input.schedule.entry(block->id()));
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
            expect_borrowed(source.terminator.exit,
                            input.schedule.exit(block->id()));
            auto edges = block->block_successor_edges();
            ASSERT_EQ(source.terminator.edges.size(), edges.size());
            for(size_t j = 0; j < edges.size(); ++j)
            {
                const auto *edge = edges[j];
                ASSERT_EQ(1u, edge->arguments().size());
                EXPECT_EQ(parameter,
                          edge->arguments().front().instruction_id());
                expect_borrowed(source.terminator.edges[j].transfers,
                                input.schedule.edge(edge->id()));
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

        auto [graph, overlay] =
            materialize_cfg(session, *input.graph, input.schedule,
                            fixture.scratch, input.frame_layout, {});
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
          "version":3,
          "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
          "stack_slots":[],
          "blocks":[
            {"id":900,"entry":[],"body":[{"id":70,"before":[]}],
             "terminator":{"kind":"unconditional_branch","id":901,
               "before":[],"exit":[],"target":15,"transfers":[]}},
            {"id":15,"entry":[[["x1","x0"]]],"body":[],
             "terminator":{"kind":"unconditional_branch","id":13,
               "before":[[],[["x2","x1"]],[]],
               "exit":[[["d1","d2"],["d2","d1"]]],
               "target":15,"transfers":[[["d1","d2"],["d2","d1"]]]}}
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
        expect_borrowed(source.entry, input.schedule.entry(loop->id()));
        expect_borrowed(source.terminator.before, input.schedule.before(id));
        expect_borrowed(source.terminator.exit,
                        input.schedule.exit(loop->id()));
        expect_borrowed(source.terminator.edges[0].transfers,
                        input.schedule.edge(back->id()));

        auto [graph, overlay] =
            materialize_cfg(session, *input.graph, input.schedule,
                            fixture.scratch, input.frame_layout, {});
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

    namespace
    {
        using Json = nlohmann::json;

        Json branch_input()
        {
            return Json::parse(R"({
              "version":3,
              "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
              "stack_slots":[{"kind":"spill_slot","byte_offset":-24},{"kind":"spill_slot","byte_offset":-72}],
              "blocks":[{"id":9,"entry":[],"body":[{"id":13,"before":[]}],
                "terminator":{"id":7,"kind":"conditional_branch","before":[],"exit":[],
                  "true":{"target":9,"transfers":[[["xstack0","xstack1"],["xstack1","xstack0"]]]},
                  "false":{"target":9,"transfers":[[["dstack0","dstack1"],["dstack1","dstack0"]]]}}}]
            })");
        }

        Fixture branch_fixture()
        {
            return parse_fixture(branch_input().dump());
        }

        Fixture direct_branch_fixture()
        {
            Json fixture = branch_input();
            Json &term = fixture["blocks"][0]["terminator"];
            term["true"]["transfers"] = Json::array();
            term["false"]["transfers"] = Json::array();
            return parse_fixture(fixture.dump());
        }

        void expect_rejection(const Fixture &fixture, const FixtureInput &input,
                              const MaterializedCFG &output,
                              const char *message)
        {
            try
            {
                serialize_result(fixture, input, output);
                FAIL() << "projection accepted inconsistent CFG";
            }
            catch(const std::runtime_error &e)
            {
                EXPECT_STREQ(message, e.what());
            }
        }
    }  // namespace

    TEST(JitMaterializerRunner, SerializesObservedScratchAndStackOperands)
    {
        const auto fixture = branch_fixture();
        CompilationSession session{test::compiler_thread()};
        auto input = build_input(session, fixture);
        auto output = materialize_cfg(session, *input.graph, input.schedule,
                                      fixture.scratch, input.frame_layout, {});
        auto blocks =
            Json::parse(serialize_result(fixture, input, output)).at("blocks");
        ASSERT_EQ(3u, blocks.size());
        EXPECT_EQ(blocks[1]["id"], Json::array({9, "true"}));
        EXPECT_EQ(blocks[2]["id"], Json::array({9, "false"}));
        EXPECT_EQ(blocks[1]["body"], Json::parse(R"([
          ["load","xsaved","xstack0"],["load","xtemporary","xstack1"],
          ["store","xstack0","xtemporary"],["store","xstack1","xsaved"]])"));
        EXPECT_EQ(blocks[2]["body"], Json::parse(R"([
          ["load","dsaved","dstack0"],["load","dtemporary","dstack1"],
          ["store","dstack0","dtemporary"],["store","dstack1","dsaved"]])"));

        // Decode the same physical copies with different bindings. The
        // serializer must expose the difference even if every name resolves.
        auto other = fixture;
        std::swap(other.scratch.gpr.saved, other.scratch.gpr.temporary);
        std::swap(other.slots[0], other.slots[1]);
        auto changed = Json::parse(serialize_result(other, input, output));
        EXPECT_EQ(changed["blocks"][1]["body"][0],
                  Json::array({"load", "xtemporary", "xstack1"}));
        other.slots[1] = {StackLocationKind::IncomingParameter, -24};
        expect_rejection(other, input, output, "unmapped stack location");
        other.slots[1] = {StackLocationKind::SpillSlot, -32};
        expect_rejection(other, input, output, "unmapped stack location");
    }

    TEST(JitMaterializerRunner, VerifiesEachRunIncludingEmptyRuns)
    {
        const Fixture fixture = parse_fixture(R"({
          "version":3,
          "scratch":{"gpr":{"saved":16,"temporary":17},"simd":{"saved":30,"temporary":31}},
          "stack_slots":[],
          "blocks":[{"id":9,"entry":[[["x1","x2"]]],"body":[{"id":13,"before":[]}],
            "terminator":{"id":7,"kind":"terminal","before":[[["x3","x2"]]]}}]
        })");
        CompilationSession session{test::compiler_thread()};
        const FixtureInput input = build_input(session, fixture);
        const Block *source = input.graph->blocks()[0];
        struct Move
        {
            PhysicalRegister dst;
            PhysicalRegister src;
        };
        auto build = [&](std::initializer_list<Move> before,
                         std::initializer_list<Move> terminal) {
            auto builder = GraphBuilder::machine(session, {});
            Block *block = builder.emplace_block();
            builder.append_parameter(
                block, source->parameter_at(0).as<ParameterInstruction>());
            auto emit = [&](Move move) {
                builder.emplace_instruction<RegisterMoveInstruction>(
                    block, move.dst, move.src);
            };
            for(Move move: before)
                emit(move);
            builder.append_instruction(block, source->instruction_at(0));
            for(Move move: terminal)
                emit(move);
            builder.append_instruction(block, source->instruction_at(1));
            return MaterializedCFG{builder.finalize(), {}};
        };

        const PhysicalRegister x1(RegisterClass::GPR, 1);
        const PhysicalRegister x2(RegisterClass::GPR, 2);
        const PhysicalRegister x3(RegisterClass::GPR, 3);
        const PhysicalRegister saved = fixture.scratch.gpr.saved;
        EXPECT_NO_THROW(
            serialize_result(fixture, input, build({{x1, x2}}, {{x3, x2}})));
        expect_rejection(fixture, input, build({}, {{x3, x2}}),
                         "incorrect copy origin");
        expect_rejection(fixture, input, build({{x1, x2}}, {}),
                         "incorrect copy origin");
        expect_rejection(fixture, input,
                         build({{x1, x2}, {x1, x2}}, {{x3, x2}}),
                         "extra program writes");
        expect_rejection(fixture, input, build({{x3, x2}}, {{x1, x2}}),
                         "incorrect copy origin");

        // Even when both runs need x2, its saved copy cannot cross the
        // original.
        expect_rejection(fixture, input,
                         build({{saved, x2}, {x1, saved}}, {{x3, saved}}),
                         "copy reads an unnecessary or undefined input");
    }

    TEST(JitMaterializerRunner, RejectsHelperCopiesForWrongArm)
    {
        const Fixture expected = branch_fixture();
        Json fixture = branch_input();
        Json &term = fixture["blocks"][0]["terminator"];
        std::swap(term["true"], term["false"]);
        const Fixture actual = parse_fixture(fixture.dump());
        CompilationSession session{test::compiler_thread()};
        const FixtureInput input = build_input(session, actual);
        const MaterializedCFG output =
            materialize_cfg(session, *input.graph, input.schedule,
                            actual.scratch, input.frame_layout, {});
        // Both helpers still swap the same slots, but each uses the wrong
        // class.
        expect_rejection(expected, input, output,
                         "copy reads an incompatible allocation type");
    }

    TEST(JitMaterializerRunner, PreservesWrongArmRoutingForComparison)
    {
        Json fixture = branch_input();
        Json &term = fixture["blocks"][0]["terminator"];
        term["exit"] = term["true"]["transfers"];
        term["false"]["transfers"] = Json::array();
        // Exit and true cancel. Only false should have a helper.
        const Fixture expected = parse_fixture(fixture.dump());
        std::swap(term["true"], term["false"]);
        const Fixture actual = parse_fixture(fixture.dump());
        CompilationSession session{test::compiler_thread()};
        auto input = build_input(session, actual);
        auto output = materialize_cfg(session, *input.graph, input.schedule,
                                      actual.scratch, input.frame_layout, {});
        auto blocks =
            Json::parse(serialize_result(expected, input, output)).at("blocks");
        ASSERT_EQ(2u, blocks.size());
        EXPECT_EQ(blocks[1]["id"], Json::array({9, "false"}));
        EXPECT_EQ(blocks[0]["terminator"]["true"], blocks[1]["id"]);
        EXPECT_EQ(blocks[0]["terminator"]["false"], 9);
        expect_rejection(branch_fixture(), input, output,
                         "unexpected block count");
    }

    TEST(JitMaterializerRunner, RejectsMissingChangedAndExtraArguments)
    {
        const Fixture fixture = direct_branch_fixture();
        CompilationSession session{test::compiler_thread()};
        FixtureInput input = build_input(session, fixture);
        const Block *source = input.graph->blocks()[0];
        auto parameter = source->parameter_at(0).as<ParameterInstruction>();
        auto constant = source->instruction_at(0).as<ConstInstruction>();
        auto check = [&](std::vector<ProgramValueRef> arguments) {
            auto builder = GraphBuilder::machine(session, {});
            Block *block = builder.emplace_block();
            builder.append_parameter(block, parameter);
            builder.append_instruction(block, constant);
            BlockEdge *yes = builder.make_block_edge(
                block, block, source->block_successor_edges()[0]->arguments());
            BlockEdge *no = builder.make_block_edge(block, block, arguments);
            builder.emplace_instruction<ConditionalBranchInstruction>(
                block, TaggedValueRef(parameter), yes, no);
            expect_rejection(fixture, input, {builder.finalize(), {}},
                             "changed edge arguments");
        };
        check({});
        check({ProgramValueRef(constant)});
        check({ProgramValueRef(parameter), ProgramValueRef(parameter)});
    }

    TEST(JitMaterializerRunner, RejectsIncorrectOverlayParametersAndCondition)
    {
        const Fixture fixture = direct_branch_fixture();
        CompilationSession session{test::compiler_thread()};
        auto input = build_input(session, fixture);
        auto output = materialize_cfg(session, *input.graph, input.schedule,
                                      fixture.scratch, input.frame_layout, {});
        output.overlay = {};
        expect_rejection(fixture, input, output, "incorrect branch overlay");

        auto *source = input.graph->blocks()[0];
        auto constant = source->instruction_at(0).as<ConstInstruction>();
        auto builder = GraphBuilder::machine(session, {});
        auto *block = builder.emplace_block();
        builder.append_parameter(
            block, source->parameter_at(0).as<ParameterInstruction>());
        builder.append_instruction(block, constant);
        auto *yes = builder.make_block_edge(block, block);
        auto *no = builder.make_block_edge(block, block);
        builder.emplace_instruction<ConditionalBranchInstruction>(
            block, TaggedValueRef(constant), yes, no);
        expect_rejection(fixture, input, {builder.finalize(), {}},
                         "changed branch condition");

        auto other = build_input(session, fixture);
        auto wrong = materialize_cfg(session, *other.graph, other.schedule,
                                     fixture.scratch, other.frame_layout, {});
        expect_rejection(fixture, input, wrong, "incorrect block parameters");
    }
}  // namespace cl::jit::differential
