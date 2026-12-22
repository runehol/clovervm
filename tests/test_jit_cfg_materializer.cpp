#include "jit/cfg_materializer.h"

#include "jit/cfg_verifier.h"
#include "test_helpers.h"

#include <absl/container/flat_hash_map.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr PhysicalRegister x(uint8_t n)
        {
            return {RegisterClass::GPR, n};
        }
        constexpr PhysicalRegister v(uint8_t n)
        {
            return {RegisterClass::SIMD, n};
        }
        constexpr MaterializationScratch scratch{{x(16), x(17)},
                                                 {v(30), v(31)}};

        Transfer move(PhysicalRegister dst, PhysicalRegister src)
        {
            return {allocation_type_64(dst.register_class()),
                    PhysicalLocation::reg(src), PhysicalLocation::reg(dst)};
        }

        struct Schedule
        {
            absl::flat_hash_map<const Block *, TransferSequence> entries;
            absl::flat_hash_map<InstructionId, TransferSequence> instructions;
            absl::flat_hash_map<const Block *, TransferSequence> exits;
            absl::flat_hash_map<const BlockEdge *, TransferSequence> edges;

            mutable std::vector<const Block *> entry_queries;
            mutable std::vector<InstructionId> before_queries;
            mutable std::vector<const Block *> exit_queries;
            mutable std::vector<const BlockEdge *> edge_queries;

            static TransferSequence lookup(const auto &map, auto key)
            {
                auto it = map.find(key);
                return it == map.end() ? TransferSequence{} : it->second;
            }
            TransferSequence entry(const Block *b) const
            {
                entry_queries.push_back(b);
                return lookup(entries, b);
            }
            TransferSequence before(InstructionId id) const
            {
                before_queries.push_back(id);
                return lookup(instructions, id);
            }
            TransferSequence exit(const Block *b) const
            {
                exit_queries.push_back(b);
                return lookup(exits, b);
            }
            TransferSequence edge(const BlockEdge *e) const
            {
                edge_queries.push_back(e);
                return lookup(edges, e);
            }
        };

        void expect_load(Instruction instruction, PhysicalRegister dst,
                         StackLocation src)
        {
            ASSERT_EQ(InstructionKind::RegisterLoadStack, instruction.kind());
            const RegisterLoadStackInstruction load =
                instruction.as<RegisterLoadStackInstruction>();
            EXPECT_EQ(dst, load.destination());
            EXPECT_EQ(src.kind(), load.source().kind());
            EXPECT_EQ(src.frame_offset(), load.source().frame_offset());
        }

        void expect_store(Instruction instruction, StackLocation dst,
                          PhysicalRegister src)
        {
            ASSERT_EQ(InstructionKind::RegisterStoreStack, instruction.kind());
            const RegisterStoreStackInstruction store =
                instruction.as<RegisterStoreStackInstruction>();
            EXPECT_EQ(src, store.source());
            EXPECT_EQ(dst.kind(), store.destination().kind());
            EXPECT_EQ(dst.frame_offset(), store.destination().frame_offset());
        }

        void expect_move(Instruction instruction, PhysicalRegister dst,
                         PhysicalRegister src)
        {
            ASSERT_EQ(InstructionKind::RegisterMove, instruction.kind());
            auto mov = instruction.as<RegisterMoveInstruction>();
            EXPECT_EQ(dst, mov.destination());
            EXPECT_EQ(src, mov.source());
        }
    }  // namespace

    TEST(JitCfgMaterializer, EmptyScheduleRebuildsEntriesAndReusesSideExit)
    {
        test::VmTestContext context;
        auto *code = context.compile_file(L"pass");
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        builder.set_bytecode_state_order(BytecodeStateOrder(*code));
        auto *entry = builder.emplace_block();
        auto *handler = builder.emplace_block();
        builder.register_exception_entry_block(handler);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_parameter<ParameterPointerInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));

        auto source =
            builder.emplace_parameter<ParameterF64Instruction>(handler);
        auto parameter = builder.make_instruction<ParameterF64Instruction>();
        auto box =
            builder.make_instruction<BoxF64Instruction>(F64Ref(parameter));
        std::array captured{ProgramValueRef(box)};
        auto exit = builder.make_instruction<ExitToInterpreterInstruction>(
            captured, BytecodePCOffset{7});
        std::array parameters{parameter.id()};
        std::array instructions{box.id(), exit.id()};
        auto *region = builder.make_side_exit_region(parameters, instructions);
        std::array arguments{ProgramValueRef(source)};
        auto owner = builder.emplace_instruction<
            ResumeInInterpreterWithSideExitInstruction>(handler, arguments,
                                                        region->id());
        auto *original = builder.finalize();

        auto [graph, overlay] = materialize_cfg<lower_per_class>(
            session, *original, Schedule{}, scratch);
        EXPECT_NE(original, graph);
        EXPECT_TRUE(graph->is_published());
        EXPECT_EQ(IRLevel::Machine, graph->ir_level());
        EXPECT_EQ(IRLevel::MachineSSA, original->ir_level());
        EXPECT_EQ(original->storage(), graph->storage());
        ASSERT_TRUE(graph->bytecode_state_order());
        EXPECT_EQ(code, graph->bytecode_state_order()->code_object());
        ASSERT_EQ(2u, graph->blocks().size());
        EXPECT_EQ(graph->blocks()[0], graph->normal_entry_block());
        ASSERT_EQ(1u, graph->exception_entry_blocks().size());
        EXPECT_EQ(graph->blocks()[1], graph->exception_entry_blocks()[0]);
        for(size_t i = 0; i < 2; ++i)
        {
            auto *old = original->blocks()[i];
            auto *rebuilt = graph->blocks()[i];
            EXPECT_NE(old, rebuilt);
            EXPECT_EQ(old->parameter_ids(), rebuilt->parameter_ids());
            EXPECT_EQ(old->instruction_ids(), rebuilt->instruction_ids());
        }
        EXPECT_EQ(owner.id(), overlay.original_id(owner.id()));
        EXPECT_EQ(region, &graph->storage()->side_exit_region(
                              owner.side_exit_region()));
    }

    TEST(JitCfgMaterializer, TerminalOnlyCombinesEntryAndBefore)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        auto parameter = builder.emplace_parameter<ParameterInstruction>(entry);
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(parameter));
        ControlFlowGraph *original = builder.finalize();

        const PhysicalLocation source =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -1});
        const PhysicalLocation destination =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -2});
        const std::array reload{Transfer{AllocationType::GPR64, source,
                                         PhysicalLocation::reg(x(1))}};
        const std::array copy{move(x(2), x(1))};
        const std::array store{Transfer{
            AllocationType::GPR64, PhysicalLocation::reg(x(2)), destination}};
        Schedule schedule;
        schedule.entries[entry] = {reload, reload};
        schedule.instructions[ret.id()] = {copy, store};
        MaterializedCFG output = materialize_cfg<lower_per_class>(
            session, *original, schedule, scratch);

        EXPECT_EQ((std::vector<const Block *>{entry}), schedule.entry_queries);
        EXPECT_EQ(entry->instruction_ids(), schedule.before_queries);
        EXPECT_TRUE(schedule.exit_queries.empty());
        EXPECT_TRUE(schedule.edge_queries.empty());
        const Block *block = output.graph->normal_entry_block();
        ASSERT_EQ(4u, block->instruction_ids().size());
        auto load = block->instruction_at(0).as<RegisterLoadStackInstruction>();
        EXPECT_EQ(-1, load.source().frame_offset());
        EXPECT_EQ(x(1), load.destination());
        expect_move(block->instruction_at(1), x(2), x(1));
        // Composition lets the store reuse the first load across phases.
        auto saved =
            block->instruction_at(2).as<RegisterStoreStackInstruction>();
        EXPECT_EQ(-2, saved.destination().frame_offset());
        EXPECT_EQ(x(1), saved.source());
        EXPECT_EQ(ret.id(), block->instruction_ids().back());
    }

    TEST(JitCfgMaterializer, ProjectsBothScratchPairsBeforeOriginals)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto value =
            builder.emplace_instruction<ConstInstruction>(entry, Value::True());
        auto ret = builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        auto *original = builder.finalize();

        auto a = PhysicalLocation::stack({StackLocationKind::SpillSlot, -7});
        auto b =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -2});
        const std::array simd{move(v(1), v(2)), move(v(2), v(1))};
        const std::array gpr{Transfer{AllocationType::GPR64, b, a},
                             Transfer{AllocationType::GPR64, a, b}};
        const std::array last{move(x(3), x(0))};
        Schedule schedule;
        schedule.entries[entry] = {simd};
        schedule.instructions[value.id()] = {gpr};
        schedule.instructions[ret.id()] = {last};
        auto [graph, overlay] = materialize_cfg<lower_per_class>(
            session, *original, schedule, scratch);
        auto *block = graph->normal_entry_block();
        EXPECT_EQ(entry->instruction_ids(), schedule.before_queries);
        ASSERT_EQ(10u, block->instruction_ids().size());
        for(size_t i = 0; i < 2; ++i)
        {
            auto load =
                block->instruction_at(i).as<RegisterLoadStackInstruction>();
            auto store = block->instruction_at(i + 2)
                             .as<RegisterStoreStackInstruction>();
            auto cell = i == 0 ? a.stack() : b.stack();
            EXPECT_EQ(cell.frame_offset(), load.source().frame_offset());
            EXPECT_EQ(cell.kind(), load.source().kind());
            EXPECT_EQ(cell.frame_offset(), store.destination().frame_offset());
            EXPECT_EQ(cell.kind(), store.destination().kind());
            EXPECT_EQ(i == 0 ? x(16) : x(17), load.destination());
            EXPECT_EQ(i == 0 ? x(17) : x(16), store.source());
        }
        expect_move(block->instruction_at(4), v(30), v(1));
        expect_move(block->instruction_at(5), v(1), v(2));
        expect_move(block->instruction_at(6), v(2), v(30));
        EXPECT_EQ(value.id(), block->instruction_ids()[7]);
        expect_move(block->instruction_at(8), x(3), x(0));
        EXPECT_EQ(ret.id(), block->instruction_ids().back());
        for(auto id: block->instruction_ids())
            EXPECT_EQ(id, overlay.original_id(id));
        EXPECT_EQ(2u, entry->instruction_ids().size());
    }

    TEST(JitCfgMaterializer, RoutesEqualTargetsAndBackedgeInSourceArmOrder)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        auto *entry = builder.emplace_block();
        auto *loop = builder.emplace_block();
        builder.set_loop_depth(entry, 2);
        builder.set_loop_depth(loop, 1);
        auto condition = builder.emplace_parameter<ParameterInstruction>(entry);
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        auto first = builder.emplace_parameter<ParameterInstruction>(loop);
        auto second = builder.emplace_parameter<ParameterInstruction>(loop);
        std::array yes_args{ProgramValueRef(condition), ProgramValueRef(value)};
        std::array no_args{ProgramValueRef(value), ProgramValueRef(condition)};
        auto *yes = builder.make_block_edge(entry, loop, yes_args);
        auto *no = builder.make_block_edge(entry, loop, no_args);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            entry, TaggedValueRef(condition), yes, no);
        std::array back_args{ProgramValueRef(first), ProgramValueRef(second)};
        auto *back = builder.make_block_edge(loop, loop, back_args);
        auto jump = builder.emplace_instruction<UnconditionalBranchInstruction>(
            loop, back);
        auto *original = builder.finalize();
        const std::array before{move(x(4), x(3))};
        const std::array exit{move(x(1), x(0))};
        const std::array taken{move(x(2), x(1))};
        const std::array other{move(x(3), x(1))};
        const std::array repeat{move(v(5), v(4))};
        Schedule schedule;
        schedule.instructions[branch.id()] = {before};
        schedule.exits[entry] = {exit};
        schedule.edges[yes] = {taken};
        schedule.edges[no] = {other};
        schedule.edges[back] = {repeat};
        auto [graph, overlay] = materialize_cfg<lower_per_class>(
            session, *original, schedule, scratch);
        const std::vector<const Block *> sources{entry, loop};
        EXPECT_EQ(sources, schedule.entry_queries);
        EXPECT_EQ(sources, schedule.exit_queries);
        EXPECT_EQ((std::vector<InstructionId>{branch.id(), jump.id()}),
                  schedule.before_queries);
        EXPECT_EQ((std::vector<const BlockEdge *>{yes, no, back}),
                  schedule.edge_queries);
        auto blocks = graph->blocks();
        ASSERT_EQ(5u, blocks.size());
        EXPECT_FALSE(graph->bytecode_state_order());
        EXPECT_EQ(2u, blocks[0]->loop_depth());
        EXPECT_EQ(1u, blocks[1]->loop_depth());
        EXPECT_EQ(loop->parameter_ids(), blocks[1]->parameter_ids());
        expect_move(blocks[0]->instruction_at(0), x(4), x(3));
        auto rebuilt =
            blocks[0]->instruction_at(1).as<ConditionalBranchInstruction>();
        EXPECT_EQ(condition.id(), rebuilt.condition().instruction_id());
        EXPECT_NE(branch.id(), rebuilt.id());
        EXPECT_EQ(branch.id(), overlay.original_id(rebuilt.id()));
        auto jump_id = blocks[1]->instruction_ids().back();
        EXPECT_NE(jump.id(), jump_id);
        EXPECT_EQ(jump.id(), overlay.original_id(jump_id));
        std::array originals{yes, no, back};
        for(size_t i = 0; i < 3; ++i)
        {
            auto *parent = blocks[i == 2 ? 1 : 0];
            auto *helper = blocks[2 + i];
            auto *edge = parent->block_successor_edges()[i == 1 ? 1 : 0];
            EXPECT_EQ(helper, edge->target());
            EXPECT_EQ(originals[i]->arguments(), edge->arguments());
            EXPECT_EQ(parent->loop_depth(), helper->loop_depth());
            EXPECT_TRUE(helper->parameter_ids().empty());
            ASSERT_EQ(1u, helper->block_successor_edges().size());
            auto *out = helper->block_successor_edges()[0];
            EXPECT_EQ(blocks[1], out->target());
            EXPECT_TRUE(out->arguments().empty());
            auto id = helper->instruction_ids().back();
            EXPECT_EQ(id, overlay.original_id(id));
        }
        for(auto *helper: {blocks[2], blocks[3]})
        {
            ASSERT_EQ(3u, helper->instruction_ids().size());
            expect_move(helper->instruction_at(0), x(1), x(0));
            expect_move(helper->instruction_at(1),
                        helper == blocks[2] ? x(2) : x(3), x(0));
        }
        expect_move(blocks[4]->instruction_at(0), v(5), v(4));
        EXPECT_EQ(3u, blocks[1]->predecessor_edges().size());
        EXPECT_EQ(yes, entry->block_successor_edges()[0]);
        EXPECT_EQ(no, entry->block_successor_edges()[1]);
        EXPECT_EQ(back, loop->block_successor_edges()[0]);
        EXPECT_EQ(2u, back->arguments().size());

        const std::array swap{move(x(1), x(0)), move(x(0), x(1))};
        Schedule cancelled;
        cancelled.exits[loop] = {swap};
        cancelled.edges[back] = {swap};
        auto direct = materialize_cfg<lower_per_class>(session, *original,
                                                       cancelled, scratch);
        ASSERT_EQ(2u, direct.graph->blocks().size());
        auto *new_loop = direct.graph->blocks()[1];
        EXPECT_NE(loop, new_loop);
        EXPECT_EQ(1u, new_loop->instruction_ids().size());
        auto *direct_edge = new_loop->block_successor_edges()[0];
        EXPECT_NE(back, direct_edge);
        EXPECT_EQ(back->arguments(), direct_edge->arguments());
        EXPECT_EQ(new_loop, direct_edge->target());
        EXPECT_EQ(jump.id(), direct.overlay.original_id(
                                 new_loop->instruction_ids().back()));

        // On a shared target, only the arm that repeats the exit swap
        // cancels it. The other arm still has to execute the swap.
        cancelled.exits[entry] = {swap};
        cancelled.edges[yes] = {swap};
        auto partial = materialize_cfg<lower_per_class>(session, *original,
                                                        cancelled, scratch);
        const auto &routed = partial.graph->blocks();
        ASSERT_EQ(3u, routed.size());
        auto split =
            routed[0]->instruction_at(0).as<ConditionalBranchInstruction>();
        EXPECT_EQ(routed[1], split.true_edge()->target());
        EXPECT_EQ(routed[2], split.false_edge()->target());
        ASSERT_EQ(1u, routed[2]->block_successor_edges().size());
        EXPECT_EQ(routed[1], routed[2]->block_successor_edges()[0]->target());
        EXPECT_EQ(4u, routed[2]->instructions().size());
    }

    TEST(JitCfgMaterializer, JumpSeparatesBeforeFromBothEdgeClasses)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        BlockEdge *edge = builder.make_block_edge(entry, target);
        auto jump = builder.emplace_instruction<UnconditionalBranchInstruction>(
            entry, edge);
        auto value = builder.emplace_instruction<ConstInstruction>(
            target, Value::True());
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(value));
        ControlFlowGraph *original = builder.finalize();

        const std::array swap{move(x(1), x(0)), move(x(0), x(1))};
        const std::array before{move(x(4), x(3))};
        const std::array exit{move(x(1), x(0))};
        const std::array taken{move(x(2), x(1))};
        const std::array repeat{move(v(5), v(4))};
        Schedule mixed;
        mixed.entries[entry] = {swap};
        mixed.instructions[jump.id()] = {swap, before};
        mixed.exits[entry] = {exit};
        mixed.edges[edge] = {repeat, taken};
        MaterializedCFG output = materialize_cfg<lower_per_class>(
            session, *original, mixed, scratch);
        const auto &result = output.graph->blocks();
        ASSERT_EQ(3u, result.size());
        ASSERT_EQ(2u, result[0]->instruction_ids().size());
        expect_move(result[0]->instruction_at(0), x(4), x(3));
        EXPECT_EQ(result[2], result[0]->block_successor_edges()[0]->target());
        ASSERT_EQ(4u, result[2]->instruction_ids().size());
        expect_move(result[2]->instruction_at(0), x(1), x(0));
        expect_move(result[2]->instruction_at(1), x(2), x(0));
        expect_move(result[2]->instruction_at(2), v(5), v(4));

        // The same typed schedule selects either algorithm. Mixed lowering
        // preserves first-destination order across register classes.
        const MaterializedCFG ordered =
            materialize_cfg<materializer::lower_transfers>(session, *original,
                                                           mixed, scratch);
        const auto &blocks = ordered.graph->blocks();
        ASSERT_EQ(3u, blocks.size());
        ASSERT_EQ(4u, blocks[2]->instruction_ids().size());
        expect_move(blocks[2]->instruction_at(0), x(1), x(0));
        expect_move(blocks[2]->instruction_at(1), v(5), v(4));
        expect_move(blocks[2]->instruction_at(2), x(2), x(0));
    }

    TEST(JitCfgMaterializer, MixedEntryAndBeforeComposeInResolverOrder)
    {
        using enum AllocationType;
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const ConstInstruction value =
            builder.emplace_instruction<ConstInstruction>(entry, Value::True());
        const BareReturnInstruction ret =
            builder.emplace_instruction<BareReturnInstruction>(
                entry, TaggedValueRef(value));
        ControlFlowGraph *original = builder.finalize();

        const PhysicalLocation a =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -1});
        const PhysicalLocation b =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -2});
        const std::array incoming{
            Transfer{GPR64, PhysicalLocation::reg(x(1)), a},
            Transfer{SIMD64, a, PhysicalLocation::reg(v(0))},
            Transfer{SIMD64, PhysicalLocation::reg(v(1)), b},
            Transfer{GPR64, b, PhysicalLocation::reg(x(2))}};
        const std::array before{Transfer{SIMD64, PhysicalLocation::reg(v(0)),
                                         PhysicalLocation::reg(v(2))}};
        Schedule schedule;
        schedule.entries[entry] = {incoming};
        schedule.instructions[value.id()] = {before};
        const MaterializedCFG output =
            materialize_cfg<materializer::lower_transfers>(session, *original,
                                                           schedule, scratch);
        const CfgVerificationResult verified = verify_cfg(*output.graph);
        ASSERT_TRUE(verified.valid) << verified.message;
        EXPECT_EQ(IRLevel::Machine, output.graph->ir_level());
        const Block *block = output.graph->normal_entry_block();
        ASSERT_EQ(7u, block->instruction_ids().size());
        expect_load(block->instruction_at(0), v(0), a.stack());
        expect_load(block->instruction_at(1), x(2), b.stack());
        // The composed second read of a reuses the load into v0.
        expect_move(block->instruction_at(2), v(2), v(0));
        expect_store(block->instruction_at(3), a.stack(), x(1));
        expect_store(block->instruction_at(4), b.stack(), v(1));
        EXPECT_EQ(value.id(), block->instruction_ids()[5]);
        EXPECT_EQ(ret.id(), block->instruction_ids()[6]);
        EXPECT_EQ(value.id(), output.overlay.original_id(value.id()));
    }

    TEST(JitCfgMaterializer, MixedExitCycleCancelsOnlyOnOneArm)
    {
        using enum AllocationType;
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        const ParameterInstruction condition =
            builder.emplace_parameter<ParameterInstruction>(entry);
        const ParameterInstruction result =
            builder.emplace_parameter<ParameterInstruction>(target);
        builder.emplace_parameter<ParameterInstruction>(target);
        const std::array args{ProgramValueRef(condition),
                              ProgramValueRef(condition)};
        BlockEdge *yes = builder.make_block_edge(entry, target, args);
        BlockEdge *no = builder.make_block_edge(entry, target, args);
        const ConditionalBranchInstruction branch =
            builder.emplace_instruction<ConditionalBranchInstruction>(
                entry, TaggedValueRef(condition), yes, no);
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(result));
        ControlFlowGraph *original = builder.finalize();

        const PhysicalLocation a =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -7});
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -7});
        const PhysicalLocation b =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        const std::array swap{Transfer{GPR64, b, alias},
                              Transfer{SIMD64, a, b}};
        const std::array undo{Transfer{SIMD64, b, a},
                              Transfer{GPR64, alias, b}};
        Schedule schedule;
        schedule.exits[entry] = {swap};
        schedule.edges[yes] = {undo};
        const MaterializedCFG output =
            materialize_cfg<materializer::lower_transfers>(session, *original,
                                                           schedule, scratch);
        const CfgVerificationResult verified = verify_cfg(*output.graph);
        ASSERT_TRUE(verified.valid) << verified.message;
        const auto &blocks = output.graph->blocks();
        ASSERT_EQ(3u, blocks.size());
        const Block *helper = blocks[2];
        const ConditionalBranchInstruction rebuilt =
            blocks[0]->instruction_at(0).as<ConditionalBranchInstruction>();
        EXPECT_NE(branch.id(), rebuilt.id());
        EXPECT_EQ(branch.id(), output.overlay.original_id(rebuilt.id()));
        EXPECT_EQ(condition.id(), rebuilt.condition().instruction_id());
        EXPECT_EQ(blocks[1], rebuilt.true_edge()->target());
        EXPECT_EQ(helper, rebuilt.false_edge()->target());
        EXPECT_EQ(yes->arguments(), rebuilt.true_edge()->arguments());
        EXPECT_EQ(no->arguments(), rebuilt.false_edge()->arguments());
        EXPECT_EQ(target->parameter_ids(), blocks[1]->parameter_ids());
        EXPECT_TRUE(helper->parameter_ids().empty());
        ASSERT_EQ(5u, helper->instruction_ids().size());
        expect_load(helper->instruction_at(0), v(30), a.stack());
        expect_load(helper->instruction_at(1), x(17), b.stack());
        expect_store(helper->instruction_at(2), alias.stack(), x(17));
        expect_store(helper->instruction_at(3), b.stack(), v(30));
        ASSERT_EQ(1u, helper->block_successor_edges().size());
        EXPECT_EQ(blocks[1], helper->block_successor_edges()[0]->target());
        EXPECT_TRUE(helper->block_successor_edges()[0]->arguments().empty());
        const InstructionId jump = helper->instruction_ids().back();
        EXPECT_EQ(jump, output.overlay.original_id(jump));
    }

    TEST(JitCfgMaterializer, RejectsUnrepresentableMachineCopyWidths)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        const ParameterInstruction value =
            builder.emplace_parameter<ParameterInstruction>(entry);
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        ControlFlowGraph *original = builder.finalize();
        for(AllocationType type:
            {AllocationType::GPR32, AllocationType::SIMD128})
        {
            const std::array phase{
                Transfer{type, PhysicalLocation::reg({register_class(type), 0}),
                         PhysicalLocation::reg({register_class(type), 1})}};
            Schedule schedule;
            schedule.entries[entry] = {phase};
            EXPECT_DEATH((void)materialize_cfg<materializer::lower_transfers>(
                             session, *original, schedule, scratch),
                         "unsupported Machine copy width");
        }
    }

    TEST(JitCfgMaterializer, RejectsUnsupportedWidthsBeforeCancellation)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::MachineSSA);
        Block *entry = builder.emplace_block();
        Block *target = builder.emplace_block();
        BlockEdge *edge = builder.make_block_edge(entry, target);
        const UnconditionalBranchInstruction jump =
            builder.emplace_instruction<UnconditionalBranchInstruction>(entry,
                                                                        edge);
        const ConstInstruction value =
            builder.emplace_instruction<ConstInstruction>(target,
                                                          Value::True());
        builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(value));
        ControlFlowGraph *original = builder.finalize();

        auto reject = [&](const Schedule &schedule) {
            EXPECT_DEATH((void)materialize_cfg<lower_per_class>(
                             session, *original, schedule, scratch),
                         "unsupported Machine copy width");
            EXPECT_DEATH((void)materialize_cfg<materializer::lower_transfers>(
                             session, *original, schedule, scratch),
                         "unsupported Machine copy width");
        };
        for(AllocationType type:
            {AllocationType::GPR32, AllocationType::SIMD128})
        {
            const PhysicalLocation a =
                PhysicalLocation::reg({register_class(type), 0});
            const PhysicalLocation b =
                PhysicalLocation::reg({register_class(type), 1});
            const std::array swap{Transfer{type, a, b}, Transfer{type, b, a}};

            Schedule before;
            before.instructions[jump.id()] = {swap, swap};
            reject(before);

            Schedule at_entry;
            at_entry.entries[entry] = {swap};
            at_entry.instructions[jump.id()] = {swap};
            reject(at_entry);

            Schedule on_edge;
            on_edge.exits[entry] = {swap};
            on_edge.edges[edge] = {swap};
            reject(on_edge);
        }
    }
}  // namespace cl::jit
