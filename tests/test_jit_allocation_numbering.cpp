#include "jit/allocation/frequency.h"
#include "jit/allocation/numbering.h"

#include "jit/compilation_session.h"
#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <vector>

namespace cl::jit::allocation
{
    namespace
    {
        ControlFlowGraph *loop_graph(CompilationSession &session)
        {
            GraphBuilder builder(session, IRLevel::MachineSSA);
            Block *entry = builder.emplace_block();
            Block *loop = builder.emplace_block();
            Block *done = builder.emplace_block();
            builder.set_loop_depth(loop, 1);
            const auto a =
                builder.emplace_parameter<ParameterInstruction>(entry);
            builder.emplace_parameter<ParameterInstruction>(entry);
            const auto b = builder.emplace_instruction<ConstInstruction>(
                entry, Value::from_smi(1));
            const std::array args{ProgramValueRef(a), ProgramValueRef(b)};
            builder.emplace_instruction<UnconditionalBranchInstruction>(
                entry, builder.make_block_edge(entry, loop, args));

            const auto x =
                builder.emplace_parameter<ParameterInstruction>(loop);
            const auto y =
                builder.emplace_parameter<ParameterInstruction>(loop);
            const std::array back{ProgramValueRef(y), ProgramValueRef(x)};
            const std::array result{ProgramValueRef(y)};
            builder.emplace_instruction<ConditionalBranchInstruction>(
                loop, TaggedValueRef(x),
                builder.make_block_edge(loop, loop, back),
                builder.make_block_edge(loop, done, result));

            const auto value =
                builder.emplace_parameter<ParameterInstruction>(done);
            builder.emplace_instruction<BareReturnInstruction>(
                done, TaggedValueRef(value));
            return builder.finalize();
        }
    }  // namespace

    TEST(JitAllocationNumbering, RepeatsGraphOrderAcrossBackedge)
    {
        CompilationSession session{cl::test::compiler_thread()};
        const ControlFlowGraph &graph = *loop_graph(session);
        std::vector<Position> parameters, instructions, arguments, stops;
        const auto scanned = for_each_numbered_block(
            graph, [&](const Block &block, BlockPositions p) {
                parameters.insert(parameters.end(),
                                  block.parameter_ids().size(), p.parameters());
                for(size_t i = 0; i < block.instruction_ids().size(); ++i)
                    instructions.push_back(p.instruction(i));
                for(const BlockEdge *edge: block.block_successor_edges())
                    arguments.insert(arguments.end(), edge->arguments().size(),
                                     p.exit);
                stops.push_back(p.stop);
                return Result<void, int>::ok();
            });
        ASSERT_TRUE(scanned);
        EXPECT_EQ((std::vector<Position>{1, 1, 9, 9, 15}), parameters);
        EXPECT_EQ((std::vector<Position>{2, 4, 10, 16}), instructions);
        EXPECT_EQ((std::vector<Position>{6, 6, 12, 12, 12}), arguments);
        EXPECT_EQ((std::vector<Position>{7, 13, 18}), stops);

        // Publication visits the same original blocks, including the terminal
        // block whose exit pair is reserved but carries no arguments.
        std::vector<const Block *> blocks;
        std::vector<Position> starts, exits, published;
        for_each_numbered_block(
            graph, [&](const Block &block, const BlockPositions &p) {
                blocks.push_back(&block);
                starts.push_back(p.start);
                exits.push_back(p.exit);
                for(size_t i = 0; i < block.instruction_ids().size(); ++i)
                    published.push_back(p.instruction(i));
            });
        EXPECT_EQ(instructions, published);
        EXPECT_EQ((std::vector<const Block *>(graph.blocks().begin(),
                                              graph.blocks().end())),
                  blocks);
        EXPECT_EQ((std::vector<Position>{0, 8, 14}), starts);
        EXPECT_EQ((std::vector<Position>{6, 12, 18}), exits);
    }

    TEST(JitAllocationNumbering, FrequenciesChangeAtBlockStarts)
    {
        CompilationSession session{cl::test::compiler_thread()};
        const ControlFlowGraph &graph = *loop_graph(session);
        std::vector<Frequency> frequencies;
        for_each_numbered_block(
            graph, [&](const Block &block, BlockPositions p) {
                append_frequency(frequencies, p.start,
                                 block_frequency(block.loop_depth()));
            });
        EXPECT_EQ((std::vector<Frequency>{{0, 1}, {8, 10}, {14, 1}}),
                  frequencies);
        EXPECT_EQ(1u, frequency_at(frequencies, 7));
        EXPECT_EQ(10u, frequency_at(frequencies, 8));
        EXPECT_EQ(10u, frequency_at(frequencies, 12));
        EXPECT_EQ(1u, frequency_at(frequencies, 14));
    }

    TEST(JitAllocationNumbering, CoalescesEqualFrequenciesAfterDepthCap)
    {
        std::vector<Frequency> frequencies;
        append_frequency(frequencies, 0, block_frequency(1));
        append_frequency(frequencies, 6, block_frequency(1));
        append_frequency(frequencies, 12, block_frequency(2));
        append_frequency(frequencies, 18, block_frequency(9));
        append_frequency(frequencies, 24, block_frequency(10));
        append_frequency(frequencies, 30, block_frequency(1));
        EXPECT_EQ((std::vector<Frequency>{
                      {0, 10}, {12, 100}, {18, 1'000'000'000}, {30, 10}}),
                  frequencies);
    }

    TEST(JitAllocationNumbering, PropagatesFirstErrorWithoutVisitingNextBlock)
    {
        CompilationSession session{cl::test::compiler_thread()};
        const ControlFlowGraph &graph = *loop_graph(session);
        std::vector<Position> starts;
        const auto result = for_each_numbered_block(
            graph, [&](const Block &, BlockPositions p) {
                starts.push_back(p.start);
                return p.start == 8 ? Result<void, int>::error(42)
                                    : Result<void, int>::ok();
            });
        ASSERT_TRUE(result.has_error());
        EXPECT_EQ(42, result.error());
        EXPECT_EQ((std::vector<Position>{0, 8}), starts);
    }
}  // namespace cl::jit::allocation
