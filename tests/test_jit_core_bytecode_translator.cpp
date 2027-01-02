#include "jit/core_bytecode_translator.h"
#include "memory/root.h"

#include "builtin_types/module_object.h"
#include "bytecode/code_object_builder.h"
#include "compiler/codegen.h"
#include "jit/compilation_session.h"
#include "jit/control_flow_graph.h"
#include "jit/core_ir_optimization.h"
#include "jit/dead_code_elimination.h"
#include "jit/graph_queries.h"
#include "jit/instruction.h"
#include "jit/machine_ssa_lowering.h"
#include "jit_managed_call_test_support.h"
#include "object_model/function.h"
#include "object_model/validity_cell.h"
#include "runtime/operator_walk.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cl::jit
{
    namespace
    {
        Value test_translated_trusted_handler(ThreadState *, Value lhs, Value)
        {
            return lhs;
        }

        Value test_translated_unary_handler(ThreadState *, Value value)
        {
            return value;
        }

        Value test_translated_ternary_handler(ThreadState *, Value first, Value,
                                              Value)
        {
            return first;
        }

        struct TranslatorFixture
        {
            TranslatorFixture()
                : activation_scope(context.thread()),
                  name(context.vm().get_or_create_interned_string_value(
                      L"<jit-core-translation-test>")),
                  code_builder(&context.vm(), nullptr,
                               TValue<ModuleObject>::from_oop(
                                   context.make_test_module_object(
                                       name, context.vm()
                                                 .global_builtins_module()
                                                 .raw_value())),
                               nullptr, name),
                  session(*context.thread()),
                  graph_builder(GraphBuilder::core(session))
            {
            }

            ValidityCell *numeric_lookup(ShapeKey key)
            {
                auto cls = key.is_inline() ? context.vm().int_class()
                                           : context.vm().float_class();
                return cls->get_or_create_mro_shape_and_contents_validity_cell(
                    context.thread());
            }

            ControlFlowGraph *translate()
            {
                CodeObject *code_object = code_builder.finalize().value();
                CoreBytecodeTranslator translator(context.vm(), *code_object,
                                                  graph_builder);
                return translator.translate();
            }

            test::VmTestContext context;
            ThreadState::ActivationScope activation_scope;
            TValue<String> name;
            CodeObjectBuilder code_builder;
            CompilationSession session;
            GraphBuilder graph_builder;
        };

        std::vector<Instruction> instructions_of_kind(const Block *block,
                                                      InstructionKind kind)
        {
            std::vector<Instruction> matches;
            for(Instruction instruction: block->instructions())
            {
                if(instruction.kind() == kind)
                {
                    matches.push_back(instruction);
                }
            }
            return matches;
        }

        void expect_conditional_loop_poll(const Block *block)
        {
            EXPECT_EQ(
                1u, instructions_of_kind(block, InstructionKind::Poll).size());
            const size_t end = block->instructions().size();
            ASSERT_GE(end, 5u);
            EXPECT_EQ(InstructionKind::Poll,
                      block->instruction_at(end - 5).kind());
            EXPECT_EQ(InstructionKind::NotPresent,
                      block->instruction_at(end - 4).kind());
            EXPECT_EQ(InstructionKind::Snapshot,
                      block->instruction_at(end - 3).kind());
            EXPECT_EQ(InstructionKind::InlineTagGuard,
                      block->instruction_at(end - 2).kind());
            EXPECT_EQ(InstructionKind::ConditionalBranch,
                      block->instruction_at(end - 1).kind());
        }

        size_t bytecode_state_size(const ControlFlowGraph &graph)
        {
            EXPECT_TRUE(graph.bytecode_state_order().has_value());
            return graph.bytecode_state_order()->size();
        }
    }  // namespace

    TEST(JitCoreBytecodeTranslator, EnterDefinesClearedLogicalSlots)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg slots(fixture.code_builder, 3);
            fixture.code_builder.emit_ldar(0, slots[2]).value();
            fixture.code_builder.emit_return(0).value();
        }
        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        ReturnInstruction result =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ReturnInstruction>();
        auto unavailable =
            instructions_of_kind(entry, InstructionKind::NotPresent);
        ASSERT_EQ(3u, unavailable.size());
        EXPECT_EQ(unavailable.back().id(),
                  result.return_value().instruction_id());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::Snapshot).empty());
    }

    TEST(JitCoreBytecodeTranslator,
         ConstantsAndRegisterTransfersPreserveProgramValueIdentity)
    {
        TranslatorFixture fixture;
        uint32_t constant_index =
            fixture.code_builder.allocate_constant(fixture.name.raw_value())
                .value();
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        2);
            fixture.code_builder.emit_lda_smi(0, 37).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_none(0).value();
            fixture.code_builder.emit_lda_constant(0, constant_index).value();
            fixture.code_builder.emit_mov(0, temporaries[1], temporaries[0])
                .value();
            fixture.code_builder.emit_ldar(0, temporaries[1]).value();
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        ASSERT_EQ(1u, graph->blocks().size());
        Block *entry = graph->normal_entry_block();

        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(3u, constants.size());
        EXPECT_EQ(Value::from_smi(37),
                  constants[0].as<ConstInstruction>().constant());
        EXPECT_EQ(Value::None(),
                  constants[1].as<ConstInstruction>().constant());
        EXPECT_EQ(fixture.name.raw_value(),
                  constants[2].as<ConstInstruction>().constant());
        EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::Mov).empty());

        ReturnInstruction return_instruction =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ReturnInstruction>();
        EXPECT_EQ(constants[0].id(),
                  return_instruction.return_value().instruction_id());
    }

    TEST(JitCoreBytecodeTranslator, MovSmiPreservesAccumulatorInSideExit)
    {
        for(int32_t value: {127, 32767, 65536})
        {
            SCOPED_TRACE(value);
            TranslatorFixture fixture;
            uint32_t resume_pc;
            {
                CodeObjectBuilder::TemporaryReg dst(fixture.code_builder);
                fixture.code_builder.emit_lda_smi(0, value).value();
                fixture.code_builder.emit_mov_smi(0, dst[0], -value - 1)
                    .value();
                resume_pc = fixture.code_builder.emit_to_bool(0).value();
                fixture.code_builder.emit_ldar(0, dst[0]).value();
                fixture.code_builder.emit_return(0).value();
            }

            ControlFlowGraph *graph = fixture.translate();
            Block *entry = graph->normal_entry_block();
            auto constants =
                instructions_of_kind(entry, InstructionKind::Const);
            auto snapshots =
                instructions_of_kind(entry, InstructionKind::Snapshot);
            ASSERT_EQ(2u, constants.size());
            ASSERT_EQ(1u, snapshots.size());
            EXPECT_EQ(Value::from_smi(value),
                      constants[0].as<ConstInstruction>().constant());
            EXPECT_EQ(Value::from_smi(-value - 1),
                      constants[1].as<ConstInstruction>().constant());
            SnapshotInstruction snapshot =
                snapshots.front().as<SnapshotInstruction>();
            EXPECT_EQ(resume_pc, snapshot.resume_pc_offset());
            const BytecodeStateOrder &order =
                graph->bytecode_state_order().value();
            ProgramValueRefRange captured = snapshot.captured_values();
            ASSERT_EQ(order.snapshot_size(), captured.size());
            auto empty =
                captured[order.continuation_position()].instruction_id();
            EXPECT_EQ(InstructionKind::NotPresent,
                      graph->storage()->instruction(empty).kind());
            EXPECT_EQ(
                empty,
                captured[order.saved_operand_position()].instruction_id());
            EXPECT_EQ(constants[0].id(),
                      captured[BytecodeStateOrder::AccumulatorPosition]
                          .instruction_id());
            EXPECT_EQ(
                constants[1].id(),
                captured[order.position_for_frame_offset(local_register(0))]
                    .instruction_id());
        }
    }

    TEST(JitCoreBytecodeTranslator, DeadTemporarySinksDespiteOutgoingStateEdge)
    {
        TranslatorFixture fixture;
        CodeObjectBuilder &code = fixture.code_builder;
        JumpTarget done(&code);
        {
            CodeObjectBuilder::TemporaryReg t(code, 2);
            code.emit_mov_smi(0, t[0], 1).value();
            code.emit_lda_smi(0, 2).value();
            code.emit_operator_reg(0, Bytecode::Add, t[0]).value();
            code.emit_jump_if_false(0, done).value();
            code.emit_to_bool(0).value();
            done.resolve().value();
            code.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        const BytecodeStateOrder &order = *graph->bytecode_state_order();
        size_t first = order.position_for_frame_offset(local_register(0));
        size_t second = order.position_for_frame_offset(local_register(1));
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        ASSERT_EQ(2u, snapshots.size());
        ProgramValueRefRange add =
            snapshots[0].as<SnapshotInstruction>().captured_values();
        ProgramValueRefRange branch =
            snapshots[1].as<SnapshotInstruction>().captured_values();
        // The add consumes t0. Both slots are dead at the branch.
        InstructionId empty = add[second].instruction_id();
        EXPECT_NE(empty, add[first].instruction_id());
        EXPECT_EQ(empty, branch[first].instruction_id());
        EXPECT_EQ(empty, branch[second].instruction_id());

        ConditionalBranchInstruction terminator =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ConditionalBranchInstruction>();
        BlockEdge *edge = terminator.true_edge();
        InstructionId initial = edge->arguments()[second].instruction_id();
        EXPECT_NE(initial, empty);
        std::vector<Instruction> fallthrough =
            instructions_of_kind(edge->target(), InstructionKind::Snapshot);
        ASSERT_EQ(1u, fallthrough.size());
        EXPECT_NE(empty, fallthrough[0]
                             .as<SnapshotInstruction>()
                             .captured_values()[second]
                             .instruction_id());

        ASSERT_TRUE(lower_to_machine_ssa(fixture.session, *graph));
        const auto &ids = entry->instruction_ids();
        EXPECT_NE(ids.end(), std::ranges::find(ids, initial));
        EXPECT_EQ(ids.end(), std::ranges::find(ids, empty));
        std::vector<Instruction> guards = instructions_of_kind(
            entry, InstructionKind::InlineTagGuardWithSideExit);
        ASSERT_FALSE(guards.empty());
        const SideExitRegion &region =
            fixture.session.storage()->side_exit_region(
                guards.back()
                    .as<InlineTagGuardWithSideExitInstruction>()
                    .side_exit_region());
        ASSERT_EQ(2u, region.instruction_ids().size());
        EXPECT_EQ(InstructionKind::NotPresent, region.instruction_at(0).kind());
        ExitToInterpreterInstruction exit =
            region.instruction_at(1).as<ExitToInterpreterInstruction>();
        EXPECT_EQ(region.instruction_at(0).id(),
                  exit.captured_values()[first].instruction_id());
        EXPECT_EQ(region.instruction_at(0).id(),
                  exit.captured_values()[second].instruction_id());
    }

    TEST(JitCoreBytecodeTranslator,
         SnapshotPreservesLocalAndHandlerOnlyTemporary)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
            context.thread(), nullptr);
        CodeObjectBuilder code(
            &context.vm(), nullptr, context.vm().global_builtins_module(),
            scope,
            context.vm().get_or_create_interned_string_value(L"<snapshot>"));
        code.configure_positional_function(0);
        RegisterIndex local =
            local_register(scope->register_slot_index_for_write(
                context.thread(), interned_string(context.thread(), L"local")));
        JumpTarget handler(&code);
        {
            CodeObjectBuilder::TemporaryReg t(code, 2);
            code.emit_lda_smi(0, 42).value();
            code.emit_star(0, local).value();
            code.emit_star(0, t[0]).value();
            code.emit_star(0, t[1]).value();
            ExceptionTableRangeBuilder range(&code, handler);
            code.emit_to_bool(0).value();
            range.close();
            code.emit_return(0).value();
            handler.resolve().value();
            code.emit_ldar(0, t[0]).value();
            code.emit_return(0).value();
        }
        CompilationSession session(*context.thread());
        auto builder = GraphBuilder::core(session);
        CoreBytecodeTranslator translator(context.vm(),
                                          *code.finalize().value(), builder);
        ControlFlowGraph *graph = translator.translate();
        std::vector<Instruction> snapshots = instructions_of_kind(
            graph->normal_entry_block(), InstructionKind::Snapshot);
        ASSERT_EQ(1u, snapshots.size());
        ProgramValueRefRange captured =
            snapshots[0].as<SnapshotInstruction>().captured_values();
        const BytecodeStateOrder &order = *graph->bytecode_state_order();
        InstructionId value =
            captured[BytecodeStateOrder::AccumulatorPosition].instruction_id();
        EXPECT_EQ(value,
                  captured[order.position_for_frame_offset(local_register(0))]
                      .instruction_id());
        EXPECT_EQ(value,
                  captured[order.position_for_frame_offset(local_register(1))]
                      .instruction_id());
        EXPECT_NE(value,
                  captured[order.position_for_frame_offset(local_register(2))]
                      .instruction_id());
    }

    TEST(JitCoreBytecodeTranslator, RegistersExceptionEntryBlocks)
    {
        TranslatorFixture fixture;
        JumpTarget handler(&fixture.code_builder);
        {
            ExceptionTableRangeBuilder range(&fixture.code_builder, handler);
            fixture.code_builder.emit_lda_none(0).value();
            fixture.code_builder.emit_raise_unwind(0).value();
            range.close();
        }
        handler.resolve().value();
        fixture.code_builder.emit_lda_none(0).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        std::span<Block *const> exception_entries =
            graph->exception_entry_blocks();
        ASSERT_EQ(1u, exception_entries.size());
        EXPECT_NE(graph->normal_entry_block(), exception_entries.front());

        std::span<Block *const> entries = graph->entry_blocks();
        ASSERT_EQ(2u, entries.size());
        EXPECT_EQ(graph->normal_entry_block(), entries[0]);
        EXPECT_EQ(exception_entries[0], entries[1]);
    }

    TEST(JitCoreBytecodeTranslator, TranslatesIdentityTests)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        2);
            fixture.code_builder.emit_lda_true(0).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_false(0).value();
            fixture.code_builder.emit_star(0, temporaries[1]).value();
            fixture.code_builder
                .emit_operator_reg(0, Bytecode::TestIs, temporaries[0])
                .value();
            fixture.code_builder.emit_ldar(0, temporaries[1]).value();
            fixture.code_builder
                .emit_operator_reg(0, Bytecode::TestIsNot, temporaries[0])
                .value();
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        std::vector<Instruction> is_instructions =
            instructions_of_kind(entry, InstructionKind::Is);
        std::vector<Instruction> is_not_instructions =
            instructions_of_kind(entry, InstructionKind::IsNot);
        ASSERT_EQ(2u, constants.size());
        ASSERT_EQ(1u, is_instructions.size());
        ASSERT_EQ(1u, is_not_instructions.size());

        IsInstruction is = is_instructions.front().as<IsInstruction>();
        EXPECT_EQ(constants[0].id(), is.lhs().instruction_id());
        EXPECT_EQ(constants[1].id(), is.rhs().instruction_id());
        IsNotInstruction is_not =
            is_not_instructions.front().as<IsNotInstruction>();
        EXPECT_EQ(constants[0].id(), is_not.lhs().instruction_id());
        EXPECT_EQ(constants[1].id(), is_not.rhs().instruction_id());
    }

    TEST(JitCoreBytecodeTranslator, BinarySMIPathsRetainGuardsAndResumePC)
    {
        struct Case
        {
            Bytecode reg;
            Bytecode immediate;
            InstructionKind kind;
        };
        constexpr Case cases[] = {
            {Bytecode::InPlaceAdd, Bytecode::InPlaceAddSmi,
             InstructionKind::AddSMI},
            {Bytecode::InPlaceSub, Bytecode::InPlaceSubSmi,
             InstructionKind::SubSMI},
            {Bytecode::InPlaceMul, Bytecode::InPlaceMulSmi,
             InstructionKind::MulSMI},
            {Bytecode::RShift, Bytecode::RShiftSmi, InstructionKind::RShiftSMI},
            {Bytecode::InPlaceRShift, Bytecode::InPlaceRShiftSmi,
             InstructionKind::RShiftSMI},
            {Bytecode::LShift, Bytecode::LShiftSmi, InstructionKind::LShiftSMI},
            {Bytecode::InPlaceLShift, Bytecode::InPlaceLShiftSmi,
             InstructionKind::LShiftSMI},
            {Bytecode::FloorDiv, Bytecode::FloorDivSmi,
             InstructionKind::FloorDivSMI},
            {Bytecode::InPlaceFloorDiv, Bytecode::InPlaceFloorDivSmi,
             InstructionKind::FloorDivSMI},
            {Bytecode::Mod, Bytecode::ModSmi, InstructionKind::ModSMI},
            {Bytecode::InPlaceMod, Bytecode::InPlaceModSmi,
             InstructionKind::ModSMI},
            {Bytecode::InPlaceAnd, Bytecode::InPlaceAndSmi,
             InstructionKind::AndSMI},
            {Bytecode::InPlaceOr, Bytecode::InPlaceOrSmi,
             InstructionKind::OrrSMI},
            {Bytecode::InPlaceXor, Bytecode::InPlaceXorSmi,
             InstructionKind::EorSMI},
        };
        for(const Case &test: cases)
        {
            for(Bytecode opcode: {test.reg, test.immediate})
            {
                SCOPED_TRACE(bytecode_name(opcode));
                TranslatorFixture fixture;
                uint32_t operator_pc;
                {
                    CodeObjectBuilder::TemporaryReg temporary(
                        fixture.code_builder, 1);
                    fixture.code_builder.emit_lda_smi(0, 19).value();
                    fixture.code_builder.emit_star(0, temporary[0]).value();
                    if(opcode == test.immediate)
                    {
                        operator_pc =
                            fixture.code_builder.emit_operator_smi(0, opcode, 3)
                                .value();
                    }
                    else
                    {
                        fixture.code_builder.emit_lda_smi(0, 3).value();
                        operator_pc =
                            fixture.code_builder
                                .emit_operator_reg(0, opcode, temporary[0])
                                .value();
                    }
                    fixture.code_builder.emit_return(0).value();
                }
                ControlFlowGraph *graph = fixture.translate();
                Block *entry = graph->normal_entry_block();
                EXPECT_EQ(1u, instructions_of_kind(entry, test.kind).size());
                auto snapshots =
                    instructions_of_kind(entry, InstructionKind::Snapshot);
                ASSERT_EQ(1u, snapshots.size());
                EXPECT_EQ(operator_pc, snapshots.front()
                                           .as<SnapshotInstruction>()
                                           .resume_pc_offset());
                EXPECT_EQ(
                    opcode == test.immediate ? 1u : 2u,
                    instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                        .size());
                EXPECT_TRUE(instructions_of_kind(
                                entry, InstructionKind::ResumeInInterpreter)
                                .empty());
            }
        }
    }

    TEST(JitCoreBytecodeTranslator, AugmentedCacheExitsResumeAtOriginalOpcode)
    {
        for(Bytecode opcode:
            {Bytecode::InPlaceAdd,         Bytecode::InPlaceSub,
             Bytecode::InPlaceMul,         Bytecode::InPlaceMatMul,
             Bytecode::InPlaceTrueDiv,     Bytecode::InPlaceFloorDiv,
             Bytecode::InPlaceBinaryPow,   Bytecode::InPlaceLShift,
             Bytecode::InPlaceRShift,      Bytecode::InPlaceMod,
             Bytecode::InPlaceOr,          Bytecode::InPlaceAnd,
             Bytecode::InPlaceXor,         Bytecode::InPlaceAddSmi,
             Bytecode::InPlaceSubSmi,      Bytecode::InPlaceMulSmi,
             Bytecode::InPlaceFloorDivSmi, Bytecode::InPlaceBinaryPowSmi,
             Bytecode::InPlaceLShiftSmi,   Bytecode::InPlaceRShiftSmi,
             Bytecode::InPlaceModSmi,      Bytecode::InPlaceOrSmi,
             Bytecode::InPlaceAndSmi,      Bytecode::InPlaceXorSmi})
        {
            SCOPED_TRACE(bytecode_name(opcode));
            TranslatorFixture fixture;
            uint32_t operator_pc;
            {
                CodeObjectBuilder::TemporaryReg temporary(fixture.code_builder,
                                                          1);
                fixture.code_builder.emit_lda_smi(0, 19).value();
                fixture.code_builder.emit_star(0, temporary[0]).value();
                if(bytecode_info(opcode).format ==
                   BytecodeFormat::SmiOperatorCacheWithContinuation)
                    operator_pc =
                        fixture.code_builder.emit_operator_smi(0, opcode, 3)
                            .value();
                else
                {
                    fixture.code_builder.emit_lda_smi(0, 3).value();
                    operator_pc =
                        fixture.code_builder
                            .emit_operator_reg(0, opcode, temporary[0])
                            .value();
                }
                fixture.code_builder.emit_return(0).value();
            }
            CodeObject *code_object = fixture.code_builder.finalize().value();
            code_object->inline_caches.operator_caches[0]
                .populate_binary_shapes(
                    ShapeKey::from_value(Value::from_smi(19)),
                    ShapeKey::from_value(Value::from_smi(3)));
            CoreBytecodeTranslator translator(
                fixture.context.vm(), *code_object, fixture.graph_builder);
            ControlFlowGraph *graph = translator.translate();
            Block *entry = graph->normal_entry_block();
            auto snapshots =
                instructions_of_kind(entry, InstructionKind::Snapshot);
            ASSERT_EQ(1u, snapshots.size());
            EXPECT_EQ(
                operator_pc,
                snapshots.front().as<SnapshotInstruction>().resume_pc_offset());
            EXPECT_EQ(1u, instructions_of_kind(
                              entry, InstructionKind::ResumeInInterpreter)
                              .size());
            EXPECT_EQ(opcode, Bytecode(code_object->code[operator_pc]));
        }
    }

    TEST(JitCoreBytecodeTranslator, LowersAddWithAnEmptyCacheToGuardedSMIAdd)
    {
        TranslatorFixture fixture;
        uint32_t add_pc;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        1);
            fixture.code_builder.emit_lda_smi(0, 19).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 23).value();
            add_pc = fixture.code_builder
                         .emit_operator_reg(0, Bytecode::Add, temporaries[0])
                         .value();
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        std::vector<Instruction> adds =
            instructions_of_kind(entry, InstructionKind::AddSMI);
        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(2u, guards.size());
        ASSERT_EQ(1u, adds.size());
        ASSERT_EQ(2u, constants.size());

        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        EXPECT_EQ(add_pc, snapshot.resume_pc_offset());
        InlineTagGuardInstruction lhs =
            guards[0].as<InlineTagGuardInstruction>();
        InlineTagGuardInstruction rhs =
            guards[1].as<InlineTagGuardInstruction>();
        EXPECT_EQ(TaggedValueClass::smi(), lhs.expected_class());
        EXPECT_EQ(TaggedValueClass::smi(), rhs.expected_class());
        EXPECT_EQ(snapshot.id(), lhs.snapshot().instruction_id());
        EXPECT_EQ(snapshot.id(), rhs.snapshot().instruction_id());
        EXPECT_EQ(constants[0].id(), lhs.value().instruction_id());
        EXPECT_EQ(constants[1].id(), rhs.value().instruction_id());

        AddSMIInstruction add = adds.front().as<AddSMIInstruction>();
        EXPECT_EQ(lhs.id(), add.lhs().instruction_id());
        EXPECT_EQ(rhs.id(), add.rhs().instruction_id());
        EXPECT_EQ(snapshot.id(), add.snapshot().instruction_id());
        ReturnInstruction return_instruction =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ReturnInstruction>();
        EXPECT_EQ(add.id(), return_instruction.return_value().instruction_id());
    }

    TEST(JitCoreBytecodeTranslator, LeavesAddWithAPopulatedCacheUnsupported)
    {
        TranslatorFixture fixture;
        uint32_t add_pc;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        1);
            fixture.code_builder.emit_lda_smi(0, 19).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 23).value();
            add_pc = fixture.code_builder
                         .emit_operator_reg(0, Bytecode::Add, temporaries[0])
                         .value();
            fixture.code_builder.emit_return(0).value();
        }
        CodeObject *code_object = fixture.code_builder.finalize().value();
        ASSERT_EQ(1u, code_object->inline_caches.operator_caches.size());
        code_object->inline_caches.operator_caches[0].populate_binary_shapes(
            ShapeKey::from_value(Value::from_smi(19)),
            ShapeKey::from_value(Value::from_smi(23)));

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                        .empty());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::AddSMI).empty());
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, resumes.size());
        EXPECT_EQ(
            add_pc,
            snapshots.front().as<SnapshotInstruction>().resume_pc_offset());
        EXPECT_EQ(resumes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1).id());
    }

    TEST(JitCoreBytecodeTranslator,
         LowersEligiblePopulatedCacheToGuardedNativeCall)
    {
        TranslatorFixture fixture;
        uint32_t add_pc;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        1);
            fixture.code_builder.emit_lda_smi(0, 19).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 23).value();
            add_pc = fixture.code_builder
                         .emit_operator_reg(0, Bytecode::Add, temporaries[0])
                         .value();
            fixture.code_builder.emit_return(0).value();
        }
        CodeObject *code_object = fixture.code_builder.finalize().value();
        Shape *float_shape =
            fixture.context.vm().float_class()->get_instance_root_shape();
        ShapeKey operand0_shape_key = ShapeKey::from_shape(float_shape);
        ShapeKey operand1_shape_key = ShapeKey::from_value(Value::from_smi(23));
        ValidityCell *immutable_validity =
            fixture.context.vm()
                .float_class()
                ->get_or_create_mro_shape_and_contents_validity_cell(
                    fixture.context.thread());
        ASSERT_EQ(ValidityCellDependencyMutability::Immutable,
                  immutable_validity->dependency_mutability());
        code_object->inline_caches.operator_caches[0] =
            OperatorInlineCache::trusted_handler_call(
                operand0_shape_key, operand1_shape_key,
                TrustedHandlerDefinition<
                    test_translated_trusted_handler,
                    TrustedHandlerEffects::Allocate,
                    TrustedHandlerSemantics::Add>::resolution(),
                immutable_validity, fixture.numeric_lookup(operand1_shape_key));

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> shape_guards =
            instructions_of_kind(entry, InstructionKind::PointerAndShapeGuard);
        std::vector<Instruction> inline_guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        std::vector<Instruction> validity_guards =
            instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
        std::vector<Instruction> calls =
            instructions_of_kind(entry, InstructionKind::NativeCall);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, shape_guards.size());
        ASSERT_EQ(1u, inline_guards.size());
        EXPECT_TRUE(validity_guards.empty());
        ASSERT_EQ(1u, calls.size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter)
                .empty());

        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        EXPECT_EQ(add_pc, snapshot.resume_pc_offset());
        ShapeGuardInstruction shape_guard =
            shape_guards.front().as<ShapeGuardInstruction>();
        EXPECT_EQ(float_shape, shape_guard.expected_shape());
        EXPECT_EQ(snapshot.id(), shape_guard.snapshot().instruction_id());
        InlineTagGuardInstruction inline_guard =
            inline_guards.front().as<InlineTagGuardInstruction>();
        EXPECT_EQ(TaggedValueClass::smi(), inline_guard.expected_class());
        EXPECT_EQ(snapshot.id(), inline_guard.snapshot().instruction_id());

        NativeCallInstruction call = calls.front().as<NativeCallInstruction>();
        ASSERT_EQ(2u, call.arguments().size());
        EXPECT_EQ(shape_guard.id(), call.arguments()[0].instruction_id());
        EXPECT_EQ(inline_guard.id(), call.arguments()[1].instruction_id());
        EXPECT_EQ(erase_trusted_handler_target(test_translated_trusted_handler),
                  call.target().function);
        EXPECT_EQ(TrustedHandlerEffects::Allocate, call.target().effects);
        ReturnInstruction return_instruction =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ReturnInstruction>();
        EXPECT_EQ(call.id(),
                  return_instruction.return_value().instruction_id());
    }

    TEST(JitCoreBytecodeTranslator,
         MutableLookupCellGuardsMatchingTrustedHandlerArgument)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        1);
            fixture.code_builder.emit_lda_smi(0, 19).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 23).value();
            fixture.code_builder
                .emit_operator_reg(0, Bytecode::Add, temporaries[0])
                .value();
            fixture.code_builder.emit_return(0).value();
        }
        CodeObject *code_object = fixture.code_builder.finalize().value();
        Shape *float_shape =
            fixture.context.vm().float_class()->get_instance_root_shape();
        ValidityCell *mutable_validity =
            fixture.context.thread()->make_internal_raw<ValidityCell>(
                ValidityCellDependencyMutability::Mutable);
        code_object->inline_caches.operator_caches[0] =
            OperatorInlineCache::trusted_handler_call(
                ShapeKey::from_shape(float_shape),
                ShapeKey::from_value(Value::from_smi(23)),
                TrustedHandlerDefinition<
                    test_translated_trusted_handler,
                    TrustedHandlerEffects::Allocate,
                    TrustedHandlerSemantics::Add>::resolution(),
                mutable_validity,
                fixture.numeric_lookup(
                    ShapeKey::from_value(Value::from_smi(23))));

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> shape_guards =
            instructions_of_kind(entry, InstructionKind::PointerAndShapeGuard);
        std::vector<Instruction> inline_guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        std::vector<Instruction> validity_guards =
            instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
        std::vector<Instruction> calls =
            instructions_of_kind(entry, InstructionKind::NativeCall);

        ASSERT_EQ(1u, shape_guards.size());
        ASSERT_EQ(1u, inline_guards.size());
        ASSERT_EQ(1u, validity_guards.size());
        ASSERT_EQ(1u, calls.size());
        ValidityCellGuardInstruction validity_guard =
            validity_guards.front().as<ValidityCellGuardInstruction>();
        EXPECT_EQ(mutable_validity, validity_guard.validity());
        EXPECT_EQ(shape_guards.front().id(),
                  validity_guard.value().instruction_id());

        NativeCallInstruction call = calls.front().as<NativeCallInstruction>();
        ASSERT_EQ(2u, call.arguments().size());
        EXPECT_EQ(validity_guard.id(), call.arguments()[0].instruction_id());
        EXPECT_EQ(inline_guards.front().id(),
                  call.arguments()[1].instruction_id());
    }

    template <TrustedHandlerSemantics Semantics, TrustedHandlerEffects Effects>
    using TestFloatBinary =
        TrustedHandlerDefinition<test_translated_trusted_handler, Effects,
                                 Semantics>;

    TEST(JitCoreBytecodeTranslator, SpecializesExactFloatBinaryTrustedHandlers)
    {
        struct Case
        {
            TrustedResolution resolution;
            InstructionKind operation_kind;
            bool boxes_result;
        };
        using S = TrustedHandlerSemantics;
        using E = TrustedHandlerEffects;
        const std::array cases = {
            Case{TestFloatBinary<S::Add, E::Allocate>::resolution(),
                 InstructionKind::AddF64, true},
            Case{TestFloatBinary<S::Sub, E::Allocate>::resolution(),
                 InstructionKind::SubF64, true},
            Case{TestFloatBinary<S::Mul, E::Allocate>::resolution(),
                 InstructionKind::MulF64, true},
            Case{TestFloatBinary<S::Equal, E::None>::resolution(),
                 InstructionKind::EqualF64, false},
            Case{TestFloatBinary<S::NotEqual, E::None>::resolution(),
                 InstructionKind::NotEqualF64, false},
            Case{TestFloatBinary<S::Less, E::None>::resolution(),
                 InstructionKind::LessF64, false},
            Case{TestFloatBinary<S::LessEqual, E::None>::resolution(),
                 InstructionKind::LessEqualF64, false},
            Case{TestFloatBinary<S::Greater, E::None>::resolution(),
                 InstructionKind::GreaterF64, false},
            Case{TestFloatBinary<S::GreaterEqual, E::None>::resolution(),
                 InstructionKind::GreaterEqualF64, false},
        };
        for(const Case &test_case: cases)
        {
            TranslatorFixture fixture;
            {
                CodeObjectBuilder::TemporaryReg temporaries(
                    fixture.code_builder, 1);
                fixture.code_builder.emit_lda_smi(0, 19).value();
                fixture.code_builder.emit_star(0, temporaries[0]).value();
                fixture.code_builder.emit_lda_smi(0, 23).value();
                fixture.code_builder
                    .emit_operator_reg(0, Bytecode::Add, temporaries[0])
                    .value();
                fixture.code_builder.emit_return(0).value();
            }
            CodeObject *code_object = fixture.code_builder.finalize().value();
            Shape *float_shape =
                fixture.context.vm().float_class()->get_instance_root_shape();
            ShapeKey float_shape_key = ShapeKey::from_shape(float_shape);
            code_object->inline_caches.operator_caches[0] =
                OperatorInlineCache::trusted_handler_call(
                    float_shape_key, float_shape_key, test_case.resolution,
                    fixture.numeric_lookup(float_shape_key),
                    fixture.numeric_lookup(float_shape_key));

            CoreBytecodeTranslator translator(
                fixture.context.vm(), *code_object, fixture.graph_builder);
            ControlFlowGraph *graph = translator.translate();
            Block *entry = graph->normal_entry_block();
            std::vector<Instruction> guards = instructions_of_kind(
                entry, InstructionKind::PointerAndShapeGuard);
            std::vector<Instruction> unboxes =
                instructions_of_kind(entry, InstructionKind::UnboxF64);
            std::vector<Instruction> operations =
                instructions_of_kind(entry, test_case.operation_kind);
            std::vector<Instruction> boxes =
                instructions_of_kind(entry, InstructionKind::BoxF64);

            ASSERT_EQ(2u, guards.size());
            ASSERT_EQ(2u, unboxes.size());
            ASSERT_EQ(1u, operations.size());
            EXPECT_EQ(test_case.boxes_result ? 1u : 0u, boxes.size());
            EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::NativeCall)
                            .empty());
            EXPECT_EQ(
                guards[0].id(),
                unboxes[0].as<UnboxF64Instruction>().source().instruction_id());
            EXPECT_EQ(
                guards[1].id(),
                unboxes[1].as<UnboxF64Instruction>().source().instruction_id());

            ReturnInstruction return_instruction =
                entry->instruction_at(entry->instructions().size() - 1)
                    .as<ReturnInstruction>();
            Instruction expected_result =
                test_case.boxes_result ? boxes.front() : operations.front();
            EXPECT_EQ(expected_result.id(),
                      return_instruction.return_value().instruction_id());
        }
    }

    TEST(JitCoreBytecodeTranslator, MixedFloatEqualityKeepsNativeCall)
    {
        for(bool not_equal: {false, true})
        {
            for(bool reflected: {false, true})
            {
                for(bool heap_integer: {false, true})
                {
                    TranslatorFixture fixture;
                    {
                        CodeObjectBuilder::TemporaryReg temporary(
                            fixture.code_builder, 1);
                        fixture.code_builder.emit_lda_smi(0, 0).value();
                        fixture.code_builder.emit_star(0, temporary[0]).value();
                        fixture.code_builder
                            .emit_operator_reg(0,
                                               not_equal
                                                   ? Bytecode::TestNotEqual
                                                   : Bytecode::TestEqual,
                                               temporary[0])
                            .value();
                        fixture.code_builder.emit_return(0).value();
                    }
                    CodeObject *code = fixture.code_builder.finalize().value();
                    ShapeKey float_key =
                        ShapeKey::from_shape(fixture.context.vm()
                                                 .float_class()
                                                 ->get_instance_root_shape());
                    ShapeKey integer_key =
                        heap_integer ? ShapeKey::from_shape(
                                           fixture.context.vm()
                                               .int_class()
                                               ->get_instance_root_shape())
                                     : ShapeKey::from_value(Value::from_smi(0));
                    ShapeKey left = reflected ? integer_key : float_key;
                    ShapeKey right = reflected ? float_key : integer_key;
                    Value method =
                        fixture.context.vm().float_class()->get_own_property(
                            interned_string(fixture.context.thread(),
                                            not_equal ? L"__ne__" : L"__eq__"));
                    auto resolver = method.get_ptr<Function>()
                                        ->code_object.extract()
                                        ->trusted_handler_resolver;
                    auto resolution = resolver(
                        &fixture.context.vm(), left, right,
                        reflected ? TrustedHandlerOperandOrder::Reflected
                                  : TrustedHandlerOperandOrder::Normal,
                        TrustedHandlerArity::Binary);
                    ASSERT_TRUE(resolution.has_trusted_handler());
                    code->inline_caches.operator_caches[0] =
                        OperatorInlineCache::trusted_handler_call(
                            left, right, resolution,
                            fixture.numeric_lookup(left),
                            fixture.numeric_lookup(right));
                    CoreBytecodeTranslator translator(
                        fixture.context.vm(), *code, fixture.graph_builder);
                    Block *entry = translator.translate()->normal_entry_block();
                    EXPECT_EQ(1u, instructions_of_kind(
                                      entry, InstructionKind::NativeCall)
                                      .size());
                    EXPECT_TRUE(
                        instructions_of_kind(entry, InstructionKind::UnboxF64)
                            .empty());
                    EXPECT_TRUE(
                        instructions_of_kind(entry, InstructionKind::EqualF64)
                            .empty());
                    EXPECT_TRUE(instructions_of_kind(
                                    entry, InstructionKind::NotEqualF64)
                                    .empty());
                }
            }
        }
    }

    TEST(JitCoreBytecodeTranslator, MixedFloatOrderingKeepsNativeCall)
    {
        struct Method
        {
            Bytecode opcode;
            const wchar_t *name;
            const wchar_t *reflected_name;
        };
        const Method methods[] = {
            {Bytecode::TestLess, L"__lt__", L"__gt__"},
            {Bytecode::TestLessEqual, L"__le__", L"__ge__"},
            {Bytecode::TestGreater, L"__gt__", L"__lt__"},
            {Bytecode::TestGreaterEqual, L"__ge__", L"__le__"},
        };
        for(const Method &method: methods)
        {
            for(bool reflected: {false, true})
            {
                for(int integer_kind: {0, 1, 2})
                {
                    TranslatorFixture fixture;
                    {
                        CodeObjectBuilder::TemporaryReg temporary(
                            fixture.code_builder, 1);
                        fixture.code_builder.emit_lda_smi(0, 0).value();
                        fixture.code_builder.emit_star(0, temporary[0]).value();
                        fixture.code_builder
                            .emit_operator_reg(0, method.opcode, temporary[0])
                            .value();
                        fixture.code_builder.emit_return(0).value();
                    }
                    CodeObject *code = fixture.code_builder.finalize().value();
                    ShapeKey float_key =
                        ShapeKey::from_shape(fixture.context.vm()
                                                 .float_class()
                                                 ->get_instance_root_shape());
                    ShapeKey integer_key =
                        integer_kind == 2
                            ? ShapeKey::from_shape(
                                  fixture.context.vm()
                                      .int_class()
                                      ->get_instance_root_shape())
                            : ShapeKey::from_value(integer_kind == 1
                                                       ? Value::True()
                                                       : Value::from_smi(0));
                    ShapeKey left = reflected ? integer_key : float_key;
                    ShapeKey right = reflected ? float_key : integer_key;
                    Value method_value =
                        fixture.context.vm().float_class()->get_own_property(
                            interned_string(fixture.context.thread(),
                                            reflected ? method.reflected_name
                                                      : method.name));
                    auto resolver = method_value.get_ptr<Function>()
                                        ->code_object.extract()
                                        ->trusted_handler_resolver;
                    auto resolution = resolver(
                        &fixture.context.vm(), left, right,
                        reflected ? TrustedHandlerOperandOrder::Reflected
                                  : TrustedHandlerOperandOrder::Normal,
                        TrustedHandlerArity::Binary);
                    ASSERT_TRUE(resolution.has_trusted_handler());
                    code->inline_caches.operator_caches[0] =
                        OperatorInlineCache::trusted_handler_call(
                            left, right, resolution,
                            fixture.numeric_lookup(left),
                            fixture.numeric_lookup(right));
                    CoreBytecodeTranslator translator(
                        fixture.context.vm(), *code, fixture.graph_builder);
                    Block *entry = translator.translate()->normal_entry_block();
                    EXPECT_EQ(1u, instructions_of_kind(
                                      entry, InstructionKind::NativeCall)
                                      .size());
                    EXPECT_TRUE(
                        instructions_of_kind(entry, InstructionKind::UnboxF64)
                            .empty());
                    EXPECT_TRUE(
                        instructions_of_kind(entry, InstructionKind::LessF64)
                            .empty());
                    EXPECT_TRUE(instructions_of_kind(
                                    entry, InstructionKind::LessEqualF64)
                                    .empty());
                    EXPECT_TRUE(
                        instructions_of_kind(entry, InstructionKind::GreaterF64)
                            .empty());
                    EXPECT_TRUE(instructions_of_kind(
                                    entry, InstructionKind::GreaterEqualF64)
                                    .empty());
                }
            }
        }
    }

    TEST(JitCoreBytecodeTranslator, SpecializesExactFloatUnaryNegation)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 19).value();
        fixture.code_builder.emit_unary_op(0, Bytecode::Neg).value();
        fixture.code_builder.emit_return(0).value();

        CodeObject *code_object = fixture.code_builder.finalize().value();
        ShapeKey float_shape_key = ShapeKey::from_shape(
            fixture.context.vm().float_class()->get_instance_root_shape());
        code_object->inline_caches
            .operator_caches[0] = OperatorInlineCache::trusted_handler_call(
            float_shape_key, ShapeKey{},
            TrustedHandlerDefinition<
                test_translated_unary_handler, TrustedHandlerEffects::Allocate,
                TrustedHandlerSemantics::Neg>::resolution(),
            fixture.context.vm()
                .float_class()
                ->get_or_create_mro_shape_and_contents_validity_cell(
                    fixture.context.thread()),
            nullptr);

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::PointerAndShapeGuard);
        std::vector<Instruction> unboxes =
            instructions_of_kind(entry, InstructionKind::UnboxF64);
        std::vector<Instruction> negations =
            instructions_of_kind(entry, InstructionKind::NegF64);
        std::vector<Instruction> boxes =
            instructions_of_kind(entry, InstructionKind::BoxF64);

        ASSERT_EQ(1u, guards.size());
        ASSERT_EQ(1u, unboxes.size());
        ASSERT_EQ(1u, negations.size());
        ASSERT_EQ(1u, boxes.size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::NativeCall).empty());
        EXPECT_EQ(guards.front().id(), unboxes.front()
                                           .as<UnboxF64Instruction>()
                                           .source()
                                           .instruction_id());
        EXPECT_EQ(unboxes.front().id(), negations.front()
                                            .as<NegF64Instruction>()
                                            .source()
                                            .instruction_id());
        EXPECT_EQ(
            negations.front().id(),
            boxes.front().as<BoxF64Instruction>().source().instruction_id());
        EXPECT_EQ(boxes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1)
                      .as<ReturnInstruction>()
                      .return_value()
                      .instruction_id());
    }

    TEST(JitCoreBytecodeTranslator,
         SpecializesExactFloatUnaryPositiveAsGuardedIdentity)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 19).value();
        fixture.code_builder.emit_unary_op(0, Bytecode::Pos).value();
        fixture.code_builder.emit_return(0).value();

        CodeObject *code_object = fixture.code_builder.finalize().value();
        ShapeKey float_shape_key = ShapeKey::from_shape(
            fixture.context.vm().float_class()->get_instance_root_shape());
        code_object->inline_caches.operator_caches[0] =
            OperatorInlineCache::trusted_handler_call(
                float_shape_key, ShapeKey{},
                TrustedHandlerDefinition<
                    test_translated_unary_handler, TrustedHandlerEffects::None,
                    TrustedHandlerSemantics::Pos>::resolution(),
                fixture.context.vm()
                    .float_class()
                    ->get_or_create_mro_shape_and_contents_validity_cell(
                        fixture.context.thread()),
                nullptr);

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::PointerAndShapeGuard);

        ASSERT_EQ(1u, guards.size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::UnboxF64).empty());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::NegF64).empty());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::BoxF64).empty());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::NativeCall).empty());
        EXPECT_EQ(guards.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1)
                      .as<ReturnInstruction>()
                      .return_value()
                      .instruction_id());
    }

    TEST(JitCoreBytecodeTranslator,
         EmptyUnaryCachesGuardSMIsAndResumeAtOperator)
    {
        for(Bytecode opcode: {Bytecode::Neg, Bytecode::Pos, Bytecode::Invert})
        {
            SCOPED_TRACE(int(opcode));
            TranslatorFixture fixture;
            fixture.code_builder.emit_lda_smi(0, 19).value();
            uint32_t operator_pc =
                fixture.code_builder.emit_unary_op(0, opcode).value();
            fixture.code_builder.emit_return(0).value();

            ControlFlowGraph *graph = fixture.translate();
            Block *entry = graph->normal_entry_block();
            auto snapshots =
                instructions_of_kind(entry, InstructionKind::Snapshot);
            auto guards =
                instructions_of_kind(entry, InstructionKind::InlineTagGuard);
            ASSERT_EQ(1u, snapshots.size());
            ASSERT_EQ(1u, guards.size());
            auto snapshot = snapshots.front().as<SnapshotInstruction>();
            auto guard = guards.front().as<InlineTagGuardInstruction>();
            EXPECT_EQ(TaggedValueClass::smi(), guard.expected_class());
            EXPECT_EQ(operator_pc, snapshot.resume_pc_offset());
            EXPECT_EQ(snapshot.id(), guard.snapshot().instruction_id());
            EXPECT_EQ(
                guard.value().instruction_id(),
                snapshot
                    .captured_values()[BytecodeStateOrder::AccumulatorPosition]
                    .instruction_id());

            auto result =
                entry->instruction_at(entry->instructions().size() - 1)
                    .as<ReturnInstruction>()
                    .return_value();
            Instruction value =
                fixture.session.storage()->instruction(result.instruction_id());
            if(opcode == Bytecode::Pos)
                EXPECT_EQ(guard.id(), value.id());
            else if(opcode == Bytecode::Neg)
            {
                auto sub = value.as<SubSMIInstruction>();
                EXPECT_EQ(guard.id(), sub.rhs().instruction_id());
                EXPECT_EQ(snapshot.id(), sub.snapshot().instruction_id());
                EXPECT_EQ(Value::from_smi(0),
                          fixture.session.storage()
                              ->instruction(sub.lhs().instruction_id())
                              .as<ConstInstruction>()
                              .constant());
            }
            else
            {
                auto invert = value.as<EorSMIInstruction>();
                EXPECT_EQ(guard.id(), invert.lhs().instruction_id());
                EXPECT_EQ(Value::from_smi(-1),
                          fixture.session.storage()
                              ->instruction(invert.rhs().instruction_id())
                              .as<ConstInstruction>()
                              .constant());
            }
        }
    }

    TEST(JitCoreBytecodeTranslator,
         EmptyTernaryCachePreservesOperandsAtOperator)
    {
        TranslatorFixture fixture;
        uint32_t operator_pc;
        int32_t first_offset;
        int32_t second_offset;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        2);
            fixture.code_builder.emit_lda_smi(0, 2).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 3).value();
            fixture.code_builder.emit_star(0, temporaries[1]).value();
            fixture.code_builder.emit_lda_smi(0, 5).value();
            operator_pc =
                fixture.code_builder
                    .emit_ternary_operator(0, Bytecode::TernaryPow,
                                           temporaries[0], temporaries[1])
                    .value();
            fixture.code_builder.emit_return(0).value();
            first_offset = temporaries[0];
            second_offset = temporaries[1];
        }
        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        auto snapshots = instructions_of_kind(entry, InstructionKind::Snapshot);
        auto resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        auto constants = instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, resumes.size());
        ASSERT_EQ(3u, constants.size());
        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        EXPECT_EQ(operator_pc, snapshot.resume_pc_offset());
        EXPECT_EQ(graph->bytecode_state_order()->snapshot_size(),
                  snapshot.captured_values().size());
        const BytecodeStateOrder &order = *graph->bytecode_state_order();
        EXPECT_EQ(constants[0].id(),
                  snapshot
                      .captured_values()[order.position_for_frame_offset(
                          first_offset)]
                      .instruction_id());
        EXPECT_EQ(constants[1].id(),
                  snapshot
                      .captured_values()[order.position_for_frame_offset(
                          second_offset)]
                      .instruction_id());
        EXPECT_EQ(
            constants[2].id(),
            snapshot.captured_values()[BytecodeStateOrder::AccumulatorPosition]
                .instruction_id());
        EXPECT_EQ(snapshot.id(), resumes.front()
                                     .as<ResumeInInterpreterInstruction>()
                                     .snapshot()
                                     .instruction_id());
        EXPECT_EQ(resumes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1).id());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::NativeCall).empty());
    }

    TEST(JitCoreBytecodeTranslator, LowersRaisingHandlerWithoutLocalCatch)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 2).value();
        fixture.code_builder.emit_unary_op(0, Bytecode::Neg).value();
        fixture.code_builder.emit_return(0).value();
        CodeObject *code = fixture.code_builder.finalize().value();
        code->inline_caches
            .operator_caches[0] = OperatorInlineCache::trusted_handler_call(
            ShapeKey::from_value(Value::from_smi(2)), ShapeKey{},
            TrustedHandlerDefinition<
                test_translated_unary_handler, TrustedHandlerEffects::MayRaise,
                TrustedHandlerSemantics::Neg>::resolution(),
            fixture.context.vm()
                .int_class()
                ->get_or_create_mro_shape_and_contents_validity_cell(
                    fixture.context.thread()),
            nullptr);

        CoreBytecodeTranslator translator(fixture.context.vm(), *code,
                                          fixture.graph_builder);
        Block *entry = translator.translate()->normal_entry_block();
        const auto calls =
            instructions_of_kind(entry, InstructionKind::NativeCall);
        ASSERT_EQ(1u, calls.size());
        EXPECT_EQ(EffectProfile::MayRaise, calls.front().effects());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter)
                .empty());
    }

    TEST(JitCoreBytecodeTranslator, LowersUnaryAndTernaryNativeCalls)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg temporaries(fixture.code_builder,
                                                        2);
            fixture.code_builder.emit_lda_smi(0, 2).value();
            fixture.code_builder.emit_unary_op(0, Bytecode::Neg).value();
            fixture.code_builder.emit_lda_smi(0, 3).value();
            fixture.code_builder.emit_star(0, temporaries[0]).value();
            fixture.code_builder.emit_lda_smi(0, 4).value();
            fixture.code_builder.emit_star(0, temporaries[1]).value();
            fixture.code_builder.emit_lda_smi(0, 5).value();
            fixture.code_builder
                .emit_ternary_operator(0, Bytecode::TernaryPow, temporaries[0],
                                       temporaries[1])
                .value();
            fixture.code_builder.emit_return(0).value();
        }

        CodeObject *code_object = fixture.code_builder.finalize().value();
        ASSERT_EQ(2u, code_object->inline_caches.operator_caches.size());
        code_object->inline_caches
            .operator_caches[0] = OperatorInlineCache::trusted_handler_call(
            ShapeKey::from_value(Value::from_smi(2)), ShapeKey{},
            TrustedHandlerDefinition<
                test_translated_unary_handler, TrustedHandlerEffects::Allocate,
                TrustedHandlerSemantics::Neg>::resolution(),
            fixture.context.vm()
                .int_class()
                ->get_or_create_mro_shape_and_contents_validity_cell(
                    fixture.context.thread()),
            nullptr);
        code_object->inline_caches
            .operator_caches[1] = OperatorInlineCache::trusted_handler_call(
            ShapeKey::from_value(Value::from_smi(3)),
            ShapeKey::from_value(Value::from_smi(4)),
            TrustedHandlerDefinition<
                test_translated_ternary_handler,
                TrustedHandlerEffects::Allocate,
                TrustedHandlerSemantics::Generic>::resolution(),
            fixture.numeric_lookup(ShapeKey::from_value(Value::from_smi(3))),
            fixture.numeric_lookup(ShapeKey::from_value(Value::from_smi(4))));

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        std::vector<Instruction> calls =
            instructions_of_kind(entry, InstructionKind::NativeCall);
        ASSERT_EQ(3u, guards.size());
        ASSERT_EQ(2u, calls.size());
        EXPECT_EQ(1u, calls[0].as<NativeCallInstruction>().arguments().size());
        EXPECT_EQ(3u, calls[1].as<NativeCallInstruction>().arguments().size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter)
                .empty());

        // The following LdaSmi discards the allocation-only unary result.
        ASSERT_TRUE(optimize_core_ir(fixture.session, *graph));
        const auto remaining =
            instructions_of_kind(entry, InstructionKind::NativeCall);
        ASSERT_EQ(1u, remaining.size());
        EXPECT_EQ(
            3u,
            remaining.front().as<NativeCallInstruction>().arguments().size());
    }

    TEST(JitCoreBytecodeTranslator, LowersAddSmiWithAnEmptyCacheToGuardedSMIAdd)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 19).value();
        uint32_t add_pc =
            fixture.code_builder.emit_operator_smi(0, Bytecode::AddSmi, -23)
                .value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        std::vector<Instruction> adds =
            instructions_of_kind(entry, InstructionKind::AddSMI);
        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, guards.size());
        ASSERT_EQ(1u, adds.size());
        ASSERT_EQ(2u, constants.size());

        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        EXPECT_EQ(add_pc, snapshot.resume_pc_offset());
        InlineTagGuardInstruction lhs =
            guards.front().as<InlineTagGuardInstruction>();
        EXPECT_EQ(TaggedValueClass::smi(), lhs.expected_class());
        EXPECT_EQ(snapshot.id(), lhs.snapshot().instruction_id());
        EXPECT_EQ(constants[0].id(), lhs.value().instruction_id());
        EXPECT_EQ(Value::from_smi(-23),
                  constants[1].as<ConstInstruction>().constant());

        AddSMIInstruction add = adds.front().as<AddSMIInstruction>();
        EXPECT_EQ(lhs.id(), add.lhs().instruction_id());
        EXPECT_EQ(constants[1].id(), add.rhs().instruction_id());
        EXPECT_EQ(snapshot.id(), add.snapshot().instruction_id());
        ReturnInstruction return_instruction =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ReturnInstruction>();
        EXPECT_EQ(add.id(), return_instruction.return_value().instruction_id());
    }

    TEST(JitCoreBytecodeTranslator,
         ReusesGuardedDefinitionForAliasedOperatorInputs)
    {
        TranslatorFixture fixture;
        fixture.code_builder.n_parameters() = 1;
        fixture.code_builder.n_positional_parameters() = 1;
        fixture.code_builder.emit_ldar(0, parameter_register(0)).value();
        fixture.code_builder
            .emit_operator_reg(0, Bytecode::Add, parameter_register(0))
            .value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        ASSERT_EQ(2u, guards.size());
        InlineTagGuardInstruction first =
            guards[0].as<InlineTagGuardInstruction>();
        InlineTagGuardInstruction second =
            guards[1].as<InlineTagGuardInstruction>();
        EXPECT_EQ(first.id(), second.value().instruction_id());

        auto optimization = optimize_core_ir(fixture.session, *graph);

        ASSERT_TRUE(optimization);
        EXPECT_TRUE(std::move(optimization).value());
        EXPECT_FALSE(first.is_poisoned());
        EXPECT_TRUE(second.is_poisoned());
    }

    TEST(JitCoreBytecodeTranslator,
         LowersSubAndMulThroughBinaryArithmeticFamily)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg temporary(fixture.code_builder, 1);
            fixture.code_builder.emit_lda_smi(0, 19).value();
            fixture.code_builder.emit_star(0, temporary[0]).value();
            fixture.code_builder.emit_lda_smi(0, 23).value();
            fixture.code_builder
                .emit_operator_reg(0, Bytecode::Sub, temporary[0])
                .value();
            fixture.code_builder.emit_operator_smi(0, Bytecode::SubSmi, -3)
                .value();
            fixture.code_builder
                .emit_operator_reg(0, Bytecode::Mul, temporary[0])
                .value();
            fixture.code_builder.emit_operator_smi(0, Bytecode::MulSmi, -3)
                .value();
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> subtracts =
            instructions_of_kind(entry, InstructionKind::SubSMI);
        ASSERT_EQ(2u, subtracts.size());
        EXPECT_EQ(BinaryArithmeticSMIWithSnapshotSubkind::SubSMI,
                  subtracts[0]
                      .as<BinaryArithmeticSMIWithSnapshotInstruction>()
                      .subkind());
        EXPECT_EQ(BinaryArithmeticSMIWithSnapshotSubkind::SubSMI,
                  subtracts[1]
                      .as<BinaryArithmeticSMIWithSnapshotInstruction>()
                      .subkind());
        std::vector<Instruction> multiplies =
            instructions_of_kind(entry, InstructionKind::MulSMI);
        ASSERT_EQ(2u, multiplies.size());
        EXPECT_EQ(BinaryArithmeticSMIWithSnapshotSubkind::MulSMI,
                  multiplies[0]
                      .as<BinaryArithmeticSMIWithSnapshotInstruction>()
                      .subkind());
        EXPECT_EQ(BinaryArithmeticSMIWithSnapshotSubkind::MulSMI,
                  multiplies[1]
                      .as<BinaryArithmeticSMIWithSnapshotInstruction>()
                      .subkind());
        EXPECT_EQ(
            4u, instructions_of_kind(entry, InstructionKind::Snapshot).size());
        EXPECT_EQ(6u,
                  instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                      .size());
    }

    TEST(JitCoreBytecodeTranslator,
         LowersBinaryLogicalBytecodesThroughTheirSMIFamily)
    {
        TranslatorFixture fixture;
        {
            CodeObjectBuilder::TemporaryReg temporary(fixture.code_builder, 1);
            fixture.code_builder.emit_lda_smi(0, 13).value();
            fixture.code_builder.emit_star(0, temporary[0]).value();
            fixture.code_builder.emit_lda_smi(0, 7).value();
            for(Bytecode opcode: {Bytecode::And, Bytecode::Or, Bytecode::Xor})
            {
                fixture.code_builder.emit_operator_reg(0, opcode, temporary[0])
                    .value();
            }
            for(Bytecode opcode:
                {Bytecode::AndSmi, Bytecode::OrSmi, Bytecode::XorSmi})
            {
                fixture.code_builder.emit_operator_smi(0, opcode, 3).value();
            }
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        EXPECT_EQ(2u,
                  instructions_of_kind(entry, InstructionKind::AndSMI).size());
        EXPECT_EQ(2u,
                  instructions_of_kind(entry, InstructionKind::OrrSMI).size());
        EXPECT_EQ(2u,
                  instructions_of_kind(entry, InstructionKind::EorSMI).size());
        EXPECT_EQ(
            6u, instructions_of_kind(entry, InstructionKind::Snapshot).size());
        EXPECT_EQ(9u,
                  instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                      .size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter)
                .empty());
    }

    TEST(JitCoreBytecodeTranslator,
         PopulatedLogicalOperatorCacheExitsToInterpreter)
    {
        TranslatorFixture fixture;
        uint32_t operator_pc;
        {
            CodeObjectBuilder::TemporaryReg temporary(fixture.code_builder, 1);
            fixture.code_builder.emit_lda_smi(0, 13).value();
            fixture.code_builder.emit_star(0, temporary[0]).value();
            fixture.code_builder.emit_lda_smi(0, 7).value();
            operator_pc = fixture.code_builder
                              .emit_operator_reg(0, Bytecode::And, temporary[0])
                              .value();
            fixture.code_builder.emit_return(0).value();
        }
        CodeObject *code_object = fixture.code_builder.finalize().value();
        ASSERT_EQ(1u, code_object->inline_caches.operator_caches.size());
        code_object->inline_caches.operator_caches[0].populate_binary_shapes(
            ShapeKey::from_value(Value::from_smi(13)),
            ShapeKey::from_value(Value::from_smi(7)));

        CoreBytecodeTranslator translator(fixture.context.vm(), *code_object,
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, resumes.size());
        EXPECT_EQ(
            operator_pc,
            snapshots.front().as<SnapshotInstruction>().resume_pc_offset());
        EXPECT_EQ(resumes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1).id());
        EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                        .empty());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::AndSMI).empty());
    }

    TEST(JitCoreBytecodeTranslator,
         LowersComparisonBytecodesThroughTheirSMIFamily)
    {
        TranslatorFixture fixture;
        const std::array bytecodes = {
            Bytecode::TestEqual,   Bytecode::TestNotEqual,
            Bytecode::TestLess,    Bytecode::TestLessEqual,
            Bytecode::TestGreater, Bytecode::TestGreaterEqual,
        };
        const std::array expected_subkinds = {
            BinaryComparisonSMISubkind::EqualSMI,
            BinaryComparisonSMISubkind::NotEqualSMI,
            BinaryComparisonSMISubkind::LessSMI,
            BinaryComparisonSMISubkind::LessEqualSMI,
            BinaryComparisonSMISubkind::GreaterSMI,
            BinaryComparisonSMISubkind::GreaterEqualSMI,
        };
        {
            CodeObjectBuilder::TemporaryReg temporary(fixture.code_builder, 1);
            fixture.code_builder.emit_lda_smi(0, 13).value();
            fixture.code_builder.emit_star(0, temporary[0]).value();
            fixture.code_builder.emit_lda_smi(0, 7).value();
            for(Bytecode opcode: bytecodes)
            {
                fixture.code_builder.emit_operator_reg(0, opcode, temporary[0])
                    .value();
            }
            fixture.code_builder.emit_return(0).value();
        }

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<BinaryComparisonSMISubkind> actual_subkinds;
        for(Instruction instruction: entry->instructions())
        {
            if(BinaryComparisonSMIInstruction::accepts_kind(instruction.kind()))
            {
                actual_subkinds.push_back(
                    instruction.as<BinaryComparisonSMIInstruction>().subkind());
            }
        }
        EXPECT_EQ(
            std::vector(expected_subkinds.begin(), expected_subkinds.end()),
            actual_subkinds);
        EXPECT_EQ(
            6u, instructions_of_kind(entry, InstructionKind::Snapshot).size());
        EXPECT_EQ(12u,
                  instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                      .size());
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter)
                .empty());
    }

    TEST(JitCoreBytecodeTranslator,
         JumpIfFalseMapsFallthroughToTrueAndJumpToFalse)
    {
        TranslatorFixture fixture;
        JumpTarget jump_target(&fixture.code_builder);
        fixture.code_builder.emit_lda_true(0).value();
        fixture.code_builder.emit_jump_if_false(0, jump_target).value();
        fixture.code_builder.emit_lda_smi(0, 1).value();
        fixture.code_builder.emit_return(0).value();
        jump_target.resolve().value();
        fixture.code_builder.emit_lda_smi(0, 2).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        ASSERT_EQ(3u, graph->blocks().size());
        Block *entry = graph->blocks()[0];
        Block *fallthrough = graph->blocks()[1];
        Block *jump = graph->blocks()[2];
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, guards.size());
        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        InlineTagGuardInstruction guard =
            guards.front().as<InlineTagGuardInstruction>();
        ConditionalBranchInstruction branch =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ConditionalBranchInstruction>();

        EXPECT_EQ(4u, snapshot.resume_pc_offset());
        EXPECT_EQ(TaggedValueClass::any_inline(), guard.expected_class());
        EXPECT_EQ(snapshot.id(), guard.snapshot().instruction_id());
        EXPECT_EQ(snapshot.captured_values()[0].instruction_id(),
                  guard.value().instruction_id());
        EXPECT_EQ(guard.id(), branch.condition().instruction_id());
        EXPECT_EQ(fallthrough, branch.true_edge()->target());
        EXPECT_EQ(jump, branch.false_edge()->target());
        size_t state_size = bytecode_state_size(*graph);
        ASSERT_EQ(state_size, branch.true_edge()->arguments().size());
        ASSERT_EQ(state_size, branch.false_edge()->arguments().size());
        EXPECT_EQ(branch.condition().instruction_id(),
                  branch.true_edge()->arguments()[0].instruction_id());
        EXPECT_EQ(branch.condition().instruction_id(),
                  branch.false_edge()->arguments()[0].instruction_id());
        EXPECT_EQ(state_size, fallthrough->parameters().size());
        EXPECT_EQ(state_size, jump->parameters().size());
        EXPECT_EQ(
            InstructionKind::Parameter,
            fallthrough->parameter_at(BytecodeStateOrder::AccumulatorPosition)
                .kind());
        EXPECT_EQ(
            InstructionKind::Parameter,
            jump->parameter_at(BytecodeStateOrder::AccumulatorPosition).kind());

        const BytecodeStateOrder &state_order =
            graph->bytecode_state_order().value();
        for(Block *successor: {fallthrough, jump})
        {
            ReturnInstruction return_instruction =
                successor->instruction_at(successor->instructions().size() - 1)
                    .as<ReturnInstruction>();
            EXPECT_EQ(InstructionKind::ParameterPointer,
                      successor
                          ->parameter_at(state_order.position_for_frame_offset(
                              FrameHeaderPreviousFpOffset))
                          .kind());
            EXPECT_EQ(InstructionKind::ParameterPointer,
                      successor
                          ->parameter_at(state_order.position_for_frame_offset(
                              FrameHeaderCompiledReturnPcOffset))
                          .kind());
            EXPECT_EQ(
                successor
                    ->parameter_at(state_order.position_for_frame_offset(
                        FrameHeaderPreviousFpOffset))
                    .id(),
                return_instruction.previous_frame_pointer().instruction_id());
        }
    }

    TEST(JitCoreBytecodeTranslator,
         JumpIfTrueMapsJumpToTrueAndFallthroughToFalse)
    {
        TranslatorFixture fixture;
        JumpTarget jump_target(&fixture.code_builder);
        fixture.code_builder.emit_lda_false(0).value();
        fixture.code_builder.emit_jump_if_true(0, jump_target).value();
        fixture.code_builder.emit_lda_smi(0, 1).value();
        fixture.code_builder.emit_return(0).value();
        jump_target.resolve().value();
        fixture.code_builder.emit_lda_smi(0, 2).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        ASSERT_EQ(3u, graph->blocks().size());
        Block *entry = graph->blocks()[0];
        EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::Poll).empty());
        ConditionalBranchInstruction branch =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<ConditionalBranchInstruction>();

        EXPECT_EQ(graph->blocks()[2], branch.true_edge()->target());
        EXPECT_EQ(graph->blocks()[1], branch.false_edge()->target());
    }

    TEST(JitCoreBytecodeTranslator, CountsEachShortCircuitLoopHeaderOnce)
    {
        TranslatorFixture fixture;
        CodeObject *module =
            fixture.context.compile_file(L"def f(a, b, c, d):\n"
                                         L"    while a or b:\n"
                                         L"        if c:\n"
                                         L"            a += 1\n"
                                         L"        else:\n"
                                         L"            while c or d:\n"
                                         L"                d -= 1\n"
                                         L"        b -= 1\n"
                                         L"    return a\n");
        CodeObject *code =
            module->constant_table[0].value().get_ptr<CodeObject>();
        CoreBytecodeTranslator translator(fixture.context.vm(), *code,
                                          fixture.graph_builder);
        const ControlFlowGraph *graph = translator.translate();
        std::vector<uint32_t> depths;
        for(const Block *block: graph->blocks())
            depths.push_back(block->loop_depth());
        // Both bottom tests jump back to the same header in each loop.
        EXPECT_EQ((std::vector<uint32_t>{0, 0, 1, 1, 1, 1, 2, 2, 1, 1, 0}),
                  depths);
    }

    TEST(JitCoreBytecodeTranslator, UnconditionalAndFalseBackedges)
    {
        TranslatorFixture fixture;
        auto &code = fixture.code_builder;
        code.emit_lda_smi(0, 0).value();
        JumpTarget outer(&code);
        outer.resolve().value();
        code.emit_lda_true(0).value();
        JumpTarget inner(&code);
        inner.resolve().value();
        code.emit_lda_false(0).value();
        code.emit_loop_jump_if_false(0, inner).value();
        code.emit_loop_jump(0, outer).value();

        const ControlFlowGraph *graph = fixture.translate();
        ASSERT_EQ(4u, graph->blocks().size());
        EXPECT_EQ(0u, graph->blocks()[0]->loop_depth());
        EXPECT_EQ(1u, graph->blocks()[1]->loop_depth());
        EXPECT_EQ(2u, graph->blocks()[2]->loop_depth());
        EXPECT_EQ(1u, graph->blocks()[3]->loop_depth());
        EXPECT_TRUE(
            instructions_of_kind(graph->blocks()[1], InstructionKind::Poll)
                .empty());
        expect_conditional_loop_poll(graph->blocks()[2]);
        const Block *backedge = graph->blocks()[3];
        ASSERT_EQ(2u, backedge->instructions().size());
        EXPECT_EQ(InstructionKind::Poll, backedge->instruction_at(0).kind());
        EXPECT_EQ(InstructionKind::UnconditionalBranch,
                  backedge->instruction_at(1).kind());
    }

    TEST(JitCoreBytecodeTranslator,
         SequentialBoundaryAndLoopBackedgeCarryCompleteState)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 0).value();
        JumpTarget loop(&fixture.code_builder);
        loop.resolve().value();
        fixture.code_builder.emit_lda_true(0).value();
        fixture.code_builder.emit_loop_jump_if_true(0, loop).value();
        fixture.code_builder.emit_lda_none(0).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        ASSERT_EQ(3u, graph->blocks().size());
        Block *entry = graph->blocks()[0];
        Block *loop_block = graph->blocks()[1];
        EXPECT_EQ(0u, entry->loop_depth());
        EXPECT_EQ(1u, loop_block->loop_depth());
        EXPECT_EQ(0u, graph->blocks()[2]->loop_depth());

        UnconditionalBranchInstruction entry_branch =
            entry->instruction_at(entry->instructions().size() - 1)
                .as<UnconditionalBranchInstruction>();
        EXPECT_EQ(loop_block, entry_branch.edge()->target());
        size_t state_size = bytecode_state_size(*graph);
        ASSERT_EQ(state_size, entry_branch.edge()->arguments().size());
        ASSERT_EQ(state_size, loop_block->parameters().size());

        expect_conditional_loop_poll(loop_block);
        ConditionalBranchInstruction loop_branch =
            loop_block->instruction_at(loop_block->instructions().size() - 1)
                .as<ConditionalBranchInstruction>();
        EXPECT_EQ(loop_block, loop_branch.true_edge()->target());
        ASSERT_EQ(state_size, loop_branch.true_edge()->arguments().size());
        ASSERT_EQ(2u, loop_block->predecessor_edges().size());
        EXPECT_EQ(entry_branch.edge(), loop_block->predecessor_edges()[0]);
        EXPECT_EQ(loop_branch.true_edge(), loop_block->predecessor_edges()[1]);
    }

    TEST(JitCoreBytecodeTranslator,
         InlineTruthinessGuardsTheInputAndProducesABoolean)
    {
        for(Bytecode op: {Bytecode::ToBool, Bytecode::ToBoolNot})
        {
            SCOPED_TRACE(bytecode_name(op));
            TranslatorFixture fixture;
            fixture.code_builder.n_parameters() = 1;
            fixture.code_builder.n_positional_parameters() = 1;
            fixture.code_builder.emit_ldar(0, parameter_register(0)).value();
            uint32_t pc =
                op == Bytecode::ToBool
                    ? fixture.code_builder.emit_to_bool(0).value()
                    : fixture.code_builder.emit_to_bool_not(0).value();
            fixture.code_builder.emit_return(0).value();
            ControlFlowGraph *graph = fixture.translate();
            Block *entry = graph->normal_entry_block();
            auto guards =
                instructions_of_kind(entry, InstructionKind::InlineTagGuard);
            ASSERT_EQ(1u, guards.size());
            auto guard = guards.front().as<InlineTagGuardInstruction>();
            EXPECT_EQ(TaggedValueClass::any_inline(), guard.expected_class());
            EXPECT_EQ(pc, graph->storage()
                              ->instruction(guard.snapshot().instruction_id())
                              .as<SnapshotInstruction>()
                              .resume_pc_offset());
            auto conversions = instructions_of_kind(
                entry, op == Bytecode::ToBool ? InstructionKind::InlineTruthy
                                              : InstructionKind::InlineFalsy);
            ASSERT_EQ(1u, conversions.size());
            auto conversion =
                conversions.front().as<InlineTruthinessInstruction>();
            EXPECT_EQ(guard.id(), conversion.source().instruction_id());
            GraphQueries queries =
                graph->prepare_queries(GraphQuery::TaggedValueFacts);
            EXPECT_EQ(
                TaggedValueSet::boolean(),
                queries.tagged_value_facts_of(ProgramValueRef(conversion)));
        }
    }

    TEST(JitCoreBytecodeTranslator,
         CachedFloatTruthinessValidatesAfterNativeCall)
    {
        TranslatorFixture fixture;
        StackRoot<Value> value(fixture.context.thread(),
                               fixture.context.run_file(L"1.0"));
        uint32_t constant =
            fixture.code_builder.allocate_constant(value.value()).value();
        fixture.code_builder.emit_lda_constant(0, constant).value();
        uint32_t conversion_pc = fixture.code_builder.emit_to_bool(0).value();
        fixture.code_builder.emit_return(0).value();
        StackHeapRoot<CodeObject> code(fixture.context.thread(),
                                       fixture.code_builder.finalize().value());
        auto selected = walk_operator_table<NotImplementedPolicy::ReturnValue>(
            fixture.context.thread(), OperatorDispatchTableId::Truthiness, 0,
            OperatorCacheability::CacheableDirectOnly, value.value(),
            Value::not_present(), Value::not_present());
        ASSERT_EQ(OperatorWalkStatus::CallTrustedHandler, selected.status);
        code->inline_caches.operator_caches[0] = selected.cache_entry;
        CoreBytecodeTranslator translator(fixture.context.vm(), *code.get(),
                                          fixture.graph_builder);
        ControlFlowGraph *graph = translator.translate();
        Block *entry = graph->normal_entry_block();
        auto snapshots = instructions_of_kind(entry, InstructionKind::Snapshot);
        auto guards =
            instructions_of_kind(entry, InstructionKind::InlineTagGuard);
        ASSERT_EQ(2u, snapshots.size());
        ASSERT_EQ(
            1u,
            instructions_of_kind(entry, InstructionKind::NativeCall).size());
        ASSERT_EQ(1u, guards.size());
        EXPECT_EQ(
            conversion_pc,
            snapshots.front().as<SnapshotInstruction>().resume_pc_offset());
        auto guard = guards.front().as<InlineTagGuardInstruction>();
        EXPECT_EQ(TaggedValueClass::boolean(), guard.expected_class());
        EXPECT_EQ(
            decode_instruction(*code.get(), conversion_pc)
                .continuation_pc_offset(),
            snapshots.back().as<SnapshotInstruction>().resume_pc_offset());
        EXPECT_EQ(snapshots.back().id(), guard.snapshot().instruction_id());
    }

    struct WarmCacheTranslationTest : testing::Test
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation{thread};
        StackHeapRoot<ModuleObject> module{thread};
        CompilationSession session{*thread};

        void execute(const wchar_t *source)
        {
            CodeObject *code = context.compile_file(source);
            module = code->get_defining_module().extract();
            ASSERT_FALSE(
                thread->run_clovervm_code_object(code).is_exception_marker());
        }

        void execute_trusted(const wchar_t *source)
        {
            module = context.make_test_module_object(
                context.vm().get_or_create_interned_string_value(L"<special>"),
                context.vm().global_builtins_module().raw_value());
            auto code = thread->compile_in_module(
                source, StartRule::File, module.get(),
                LanguageMode::TrustedCloverExtensions);
            ASSERT_TRUE(code.has_value());
            ASSERT_FALSE(thread->run_clovervm_code_object(code.value())
                             .is_exception_marker());
        }

        CodeObject *code_for(const wchar_t *name)
        {
            Value function = module->get_own_property(
                context.vm().get_or_create_interned_string_value(name));
            return function.get_ptr<Function>()->code_object.extract();
        }

        ControlFlowGraph *translate(const wchar_t *name)
        {
            auto builder = GraphBuilder::core(session);
            CoreBytecodeTranslator translator(context.vm(), *code_for(name),
                                              builder);
            return translator.translate();
        }
    };

    static void check_cached_truthiness(TruthResultKind result_kind)
    {
        for(Bytecode op: {Bytecode::ToBool, Bytecode::ToBoolNot,
                          Bytecode::JumpIfTrue, Bytecode::JumpIfFalse,
                          Bytecode::LoopJumpIfTrue, Bytecode::LoopJumpIfFalse})
        {
            SCOPED_TRACE(bytecode_name(op));
            TranslatorFixture fixture;
            ThreadState *thread = fixture.context.thread();
            const bool length = result_kind == TruthResultKind::Length;
            StackRoot<> receiver(
                thread, fixture.context.run_file(
                            length ? L"class Truth:\n    def __len__(self): "
                                     L"return 2\nTruth()"
                                   : L"class Truth:\n    def __bool__(self): "
                                     L"return True\nTruth()"));
            ASSERT_FALSE(thread->has_pending_exception());
            auto &builder = fixture.code_builder;
            builder.n_parameters() = 1;
            builder.n_positional_parameters() = 1;
            const bool loop = op == Bytecode::LoopJumpIfTrue ||
                              op == Bytecode::LoopJumpIfFalse;
            const bool branch = bytecode_info(op).compound_role ==
                                BytecodeCompoundRole::ConditionalTruthiness;
            builder.emit_ldar(0, parameter_register(0)).value();
            if(branch)
            {
                JumpTarget target(&builder);
                if(loop)
                    target.resolve().value();
                JumpOn when =
                    op == Bytecode::JumpIfTrue || op == Bytecode::LoopJumpIfTrue
                        ? JumpOn::True
                        : JumpOn::False;
                builder
                    .emit_conditional_jump(0, target, when,
                                           loop ? JumpKind::Loop
                                                : JumpKind::Forward)
                    .value();
                if(!loop)
                {
                    builder.emit_lda_none(0).value();
                    target.resolve().value();
                }
            }
            else if(op == Bytecode::ToBool)
                builder.emit_to_bool(0).value();
            else
                builder.emit_to_bool_not(0).value();
            builder.emit_return(0).value();
            StackHeapRoot<CodeObject> code(thread, builder.finalize().value());
            auto selected =
                walk_operator_table<NotImplementedPolicy::ReturnValue>(
                    thread, OperatorDispatchTableId::Truthiness, 0,
                    OperatorCacheability::CacheableDirectOnly,
                    receiver.raw_value(), Value::not_present(),
                    Value::not_present());
            ASSERT_EQ(OperatorWalkStatus::CallUntrustedFunction,
                      selected.status);
            code->inline_caches.operator_caches[0] = selected.cache_entry;
            CoreBytecodeTranslator translator(fixture.context.vm(), *code.get(),
                                              fixture.graph_builder);
            ControlFlowGraph *graph = translator.translate();
            auto *block =
                loop ? graph->blocks()[1] : graph->normal_entry_block();
            auto calls = instructions_of_kind(
                block, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto call = calls.front().as<IndirectManagedCallInstruction>();
            auto guards =
                instructions_of_kind(block, InstructionKind::InlineTagGuard);
            ASSERT_EQ(1u, guards.size());
            auto guard = guards.front().as<InlineTagGuardInstruction>();
            EXPECT_EQ(call.id(), guard.value().instruction_id());
            EXPECT_EQ(length ? TaggedValueClass::smi_or_boolean()
                             : TaggedValueClass::boolean(),
                      guard.expected_class());
            InstructionId validated = guard.id();
            auto signs =
                instructions_of_kind(block, InstructionKind::NonNegativeGuard);
            ASSERT_EQ(length ? 1u : 0u, signs.size());
            if(length)
            {
                auto sign = signs.front().as<NonNegativeGuardInstruction>();
                EXPECT_EQ(guard.id(), sign.value().instruction_id());
                EXPECT_EQ(guard.snapshot().instruction_id(),
                          sign.snapshot().instruction_id());
                validated = sign.id();
            }
            auto resume = graph->storage()
                              ->instruction(guard.snapshot().instruction_id())
                              .as<SnapshotInstruction>();
            EXPECT_EQ(call.interpreter_return_pc_offset(),
                      resume.resume_pc_offset());
            EXPECT_EQ(continuation_opcode(op, bytecode_info(op).compound_role),
                      decode_instruction(*code.get(), resume.resume_pc_offset())
                          .semantic_opcode());
            auto captured = resume.captured_values();
            const auto &order = *graph->bytecode_state_order();
            EXPECT_EQ(call.id(),
                      captured[BytecodeStateOrder::AccumulatorPosition]
                          .instruction_id());
            auto kind =
                graph->storage()
                    ->instruction(captured[order.continuation_position()]
                                      .instruction_id())
                    .as<ConstInstruction>();
            EXPECT_EQ(Value::from_smi(int64_t(result_kind)), kind.constant());
            auto saved =
                captured[order.saved_operand_position()].instruction_id();
            if(branch)
            {
                EXPECT_EQ(call.dispatch_key().instruction_id(), saved);
                auto jump =
                    block->instruction_at(block->instructions().size() - 1)
                        .as<ConditionalBranchInstruction>();
                EXPECT_EQ(validated, jump.condition().instruction_id());
                for(auto *edge: {jump.true_edge(), jump.false_edge()})
                    EXPECT_EQ(saved,
                              edge->arguments()
                                  [BytecodeStateOrder::AccumulatorPosition]
                                      .instruction_id());
            }
            else
            {
                EXPECT_EQ(InstructionKind::NotPresent,
                          graph->storage()->instruction(saved).kind());
                auto conversions = instructions_of_kind(
                    block, op == Bytecode::ToBool
                               ? InstructionKind::InlineTruthy
                               : InstructionKind::InlineFalsy);
                const bool forward = !length && op == Bytecode::ToBool;
                ASSERT_EQ(forward ? 0u : 1u, conversions.size());
                if(!forward)
                    EXPECT_EQ(validated, conversions.front()
                                             .as<InlineTruthinessInstruction>()
                                             .source()
                                             .instruction_id());
            }
            EXPECT_EQ(
                loop ? 1u : 0u,
                instructions_of_kind(block, InstructionKind::Poll).size());
        }
    }

    TEST(JitCoreBytecodeTranslator, CachedTruthinessResumesAtPairedContinuation)
    {
        check_cached_truthiness(TruthResultKind::Bool);
    }

    TEST(JitCoreBytecodeTranslator, CachedLengthResumesAtPairedContinuation)
    {
        check_cached_truthiness(TruthResultKind::Length);
    }

    TEST_F(WarmCacheTranslationTest, InvalidTruthinessLookupsExitBeforeCalling)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    def __bool__(self): return True
class B:
    def __len__(self): return 1
def negate(x): return not x
def empty(x): return not x
negate(A())
empty(B())
A.__bool__ = lambda self: False
B.__len__ = lambda self: 0
)"));
        for(const wchar_t *name: {L"negate", L"empty"})
        {
            SCOPED_TRACE(name);
            const auto &stale =
                code_for(name)->inline_caches.operator_caches[0];
            ASSERT_FALSE(stale.empty());
            ASSERT_FALSE(stale.operand_lookup_validity_cells[0]->is_valid());
            Block *entry = translate(name)->normal_entry_block();
            for(auto kind: {InstructionKind::NativeCall,
                            InstructionKind::DirectManagedCall,
                            InstructionKind::IndirectManagedCall})
                EXPECT_TRUE(instructions_of_kind(entry, kind).empty());
            auto exits = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, exits.size());
            auto snapshot =
                session.storage()
                    ->instruction(exits.front()
                                      .as<ResumeInInterpreterInstruction>()
                                      .snapshot()
                                      .instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(
                Bytecode::ToBoolNot,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           GlobalReadGuardsActualOwnerAndResumesAtLoad)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
x = 42
def read(): return x
def identity(arg): return arg
def caller(): return identity(x)
def builtin(): return len
read()
caller()
builtin()
)"));
        for(const wchar_t *name: {L"read", L"caller", L"builtin"})
        {
            SCOPED_TRACE(name);
            CodeObject *code = code_for(name);
            const auto &caches = code->inline_caches.module_global_read_caches;
            ControlFlowGraph *graph = translate(name);
            Block *entry = graph->normal_entry_block();
            auto guards =
                instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
            ASSERT_FALSE(guards.empty());
            ASSERT_EQ(caches.size(), guards.size());
            for(Instruction instruction: guards)
            {
                auto guard = instruction.as<ValidityCellGuardInstruction>();
                auto snapshot =
                    session.storage()
                        ->instruction(guard.snapshot().instruction_id())
                        .as<SnapshotInstruction>();
                BytecodeInstruction site =
                    decode_instruction(*code, snapshot.resume_pc_offset());
                EXPECT_EQ(caches.size() == 1 ? Bytecode::LdaGlobal
                                             : Bytecode::LdaGlobalTo,
                          site.semantic_opcode());
                ASSERT_EQ(BytecodeOperandKind::ModuleGlobalReadCache,
                          site.operands()[1].kind);
                const auto &cache = caches.at(site.operands()[1].value);
                EXPECT_EQ(cache.lookup_validity_cell, guard.validity());
                auto owner = session.storage()
                                 ->instruction(guard.value().instruction_id())
                                 .as<ConstInstruction>();
                EXPECT_EQ(Value::from_oop(cache.slot.storage_owner),
                          owner.constant());
            }
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
            EXPECT_EQ(guards.size(),
                      instructions_of_kind(
                          entry, InstructionKind::ValidityCellGuardWithSideExit)
                          .size());
        }
    }

    TEST_F(WarmCacheTranslationTest, LoadMethodRecoversPairAtMethodCall)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def free(): return 42
class A:
    def method(self): return 5
    static = staticmethod(free)
a = A()
a.own = free
def bound(obj): return obj.method()
def static_call(obj): return obj.static()
def own(obj): return obj.own()
def constant(obj): return obj.__class__()
bound(a)
static_call(a)
own(a)
constant(a)
)"));
        for(const wchar_t *name:
            {L"bound", L"static_call", L"own", L"constant"})
        {
            SCOPED_TRACE(name);
            CodeObject *code = code_for(name);
            const auto &plan =
                code->inline_caches.attribute_read_caches.at(0).plan;
            ControlFlowGraph *graph = translate(name);
            Block *entry = graph->normal_entry_block();
            auto cells =
                instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
            // A constructor call may guard a second validity cell.
            ASSERT_FALSE(cells.empty());
            auto cell = cells.front().as<ValidityCellGuardInstruction>();
            auto before = session.storage()
                              ->instruction(cell.snapshot().instruction_id())
                              .as<SnapshotInstruction>();
            EXPECT_EQ(Bytecode::LoadMethod,
                      decode_instruction(*code, before.resume_pc_offset())
                          .semantic_opcode());
            auto guards =
                instructions_of_kind(entry, InstructionKind::ValueGuard);
            ASSERT_EQ(1u, guards.size());
            auto guard = guards.front().as<ValueGuardInstruction>();
            auto after = session.storage()
                             ->instruction(guard.snapshot().instruction_id())
                             .as<SnapshotInstruction>();
            BytecodeInstruction call =
                decode_instruction(*code, after.resume_pc_offset());
            ASSERT_EQ(Bytecode::CallMethodPositional, call.semantic_opcode());
            const BytecodeStateOrder &order = *graph->bytecode_state_order();
            auto values = after.captured_values();
            auto callable = values[order.position_for(call.sources()[0])];
            auto self = values[order.position_for(call.sources()[1])];
            if(plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
                EXPECT_EQ(cell.id(), self.instruction_id());
            else
                EXPECT_EQ(InstructionKind::NotPresent,
                          session.storage()
                              ->instruction(self.instruction_id())
                              .kind());
            constexpr size_t acc = BytecodeStateOrder::AccumulatorPosition;
            EXPECT_EQ(plan.splits_method_binding()
                          ? before.captured_values()[acc].instruction_id()
                          : callable.instruction_id(),
                      values[acc].instruction_id());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           MethodCallUsesCachedArityAndElidesReceiverGuard)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def free(x, y): return x
class A:
    def method(self, x, y): return y
    static = staticmethod(free)
a = A()
a.own = free
def bound(obj, x, y): return obj.method(y, x)
def static_call(obj, x, y): return obj.static(y, x)
def own(obj, x, y): return obj.own(y, x)
bound(a, 1, 2)
static_call(a, 1, 2)
own(a, 1, 2)
)"));
        for(const wchar_t *name: {L"bound", L"static_call", L"own"})
        {
            SCOPED_TRACE(name);
            const bool bound = std::wstring_view(name) == L"bound";
            ControlFlowGraph *graph = translate(name);
            Block *entry = graph->normal_entry_block();
            auto tags =
                instructions_of_kind(entry, InstructionKind::InlineTagGuard);
            auto identities =
                instructions_of_kind(entry, InstructionKind::ValueGuard);
            ASSERT_EQ(1u, tags.size());
            ASSERT_EQ(1u, identities.size());
            auto receiver = tags.front().as<InlineTagGuardInstruction>();
            auto identity = identities.front().as<ValueGuardInstruction>();
            EXPECT_EQ(bound ? TaggedValueClass::pointer()
                            : TaggedValueClass::not_present(),
                      receiver.expected_class());
            EXPECT_EQ(identity.snapshot().instruction_id(),
                      receiver.snapshot().instruction_id());
            auto original_receiver = receiver.value().instruction_id();
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            EXPECT_TRUE(
                instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                    .empty());
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto call = calls.front().as<IndirectManagedCallInstruction>();
            auto args = call.arguments();
            ASSERT_EQ(bound ? 3u : 2u, args.size());
            if(bound)
                EXPECT_EQ(original_receiver, args[0].instruction_id());
            EXPECT_EQ(entry->parameter_at(2).id(),
                      args[args.size() - 2].instruction_id());
            EXPECT_EQ(entry->parameter_at(1).id(),
                      args[args.size() - 1].instruction_id());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           FoldsOnlyOmittedDefaultsAfterReceiverBinding)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def free(x, y=10, z=20, *, flag=30): return x
class A:
    def method(self, x, y=10, z=20, *, flag=30): return x
    static = staticmethod(free)
def ordinary(fn, x, y): return fn(y, x)
def bound(obj, x, y): return obj.method(y, x)
def static_call(obj, x, y): return obj.static(y, x)
ordinary(free, 1, 2)
bound(A(), 1, 2)
static_call(A(), 1, 2)
)"));
        for(const wchar_t *name: {L"ordinary", L"bound", L"static_call"})
        {
            SCOPED_TRACE(name);
            ControlFlowGraph *graph = translate(name);
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            Block *entry = graph->normal_entry_block();
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto args =
                calls.front().as<IndirectManagedCallInstruction>().arguments();
            const size_t first = std::wstring_view(name) == L"bound" ? 1 : 0;
            ASSERT_EQ(first + 4, args.size());
            EXPECT_EQ(entry->parameter_at(2).id(),
                      args[first].instruction_id());
            EXPECT_EQ(entry->parameter_at(1).id(),
                      args[first + 1].instruction_id());
            auto constant = [&](size_t index) {
                return session.storage()
                    ->instruction(args[index].instruction_id())
                    .as<ConstInstruction>()
                    .constant();
            };
            EXPECT_EQ(Value::from_smi(20), constant(first + 2));
            EXPECT_EQ(Value::from_smi(30), constant(first + 3));
        }
    }

    TEST_F(WarmCacheTranslationTest, SpecialMethodsGuardOnlyManagedReceiver)
    {
        ASSERT_NO_FATAL_FAILURE(execute_trusted(LR"(
class A:
    def f(self, x=1, y=2, z=3): return z
def zero(o): return __clover_call_special__(o, "f", TypeError, "missing")
def one(o, x): return __clover_call_special__(o, "f", TypeError, "missing", x)
def two(o, x, y): return __clover_call_special__(o, "f", TypeError, "missing", x, y)
def three(o, x, y, z): return __clover_call_special__(o, "f", TypeError, "missing", x, y, z)
a = A()
zero(a)
one(a, 4)
two(a, 4, 5)
three(a, 4, 5, 6)
)"));
        constexpr std::array names{L"zero", L"one", L"two", L"three"};
        for(size_t count = 0; count < names.size(); ++count)
        {
            SCOPED_TRACE(count);
            Block *entry = translate(names[count])->normal_entry_block();
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto call = calls.front().as<IndirectManagedCallInstruction>();
            EXPECT_EQ(InstructionKind::ValidityCellGuard,
                      session.storage()
                          ->instruction(call.dispatch_key().instruction_id())
                          .kind());
            ASSERT_EQ(4u, call.arguments().size());
            EXPECT_EQ(call.dispatch_key().instruction_id(),
                      call.arguments()[0].instruction_id());
            for(size_t i = 1; i <= count; ++i)
                EXPECT_EQ(entry->parameter_at(i).id(),
                          call.arguments()[i].instruction_id());
            for(size_t i = count + 1; i < 4; ++i)
                EXPECT_EQ(
                    Value::from_smi(i),
                    session.storage()
                        ->instruction(call.arguments()[i].instruction_id())
                        .as<ConstInstruction>()
                        .constant());
        }
    }

    TEST_F(WarmCacheTranslationTest, SpecialMethodsSelectTrustedHandlerByArity)
    {
        ASSERT_NO_FATAL_FAILURE(execute_trusted(LR"(
def unary(o): return __clover_call_special__(o, "__neg__", TypeError, "missing")
def binary(o, k): return __clover_call_special__(o, "__getitem__", TypeError, "missing", k)
def ternary(o, k, v): return __clover_call_special__(o, "__setitem__", TypeError, "missing", k, v)
unary(1.5)
binary(bytearray(1), 0)
ternary(bytearray(1), 0, 42)
)"));
        EXPECT_EQ(
            1u, instructions_of_kind(translate(L"unary")->normal_entry_block(),
                                     InstructionKind::NegF64)
                    .size());
        for(const wchar_t *name: {L"binary", L"ternary"})
        {
            auto calls =
                instructions_of_kind(translate(name)->normal_entry_block(),
                                     InstructionKind::NativeCall);
            ASSERT_EQ(1u, calls.size());
            EXPECT_EQ(
                std::wstring_view(name) == L"binary" ? 2u : 3u,
                calls.front().as<NativeCallInstruction>().arguments().size());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           SingleStepOperatorsCallCachedPythonFunctions)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    def __neg__(self): return 1
    def __pos__(self): return 2
    def __invert__(self): return 3
    def __getitem__(self, key): return key
    def __setitem__(self, key, value): pass
    def __delitem__(self, key): pass
    def __contains__(self, key): return True
def neg(o): return -o
def pos(o): return +o
def invert(o): return ~o
def get(o, k): return o[k]
def store(o, k, v): o[k] = v
def delete(o, k): del o[k]
def contains(o, k): return k in o
a = A()
neg(a)
pos(a)
invert(a)
get(a, 1)
store(a, 1, 2)
delete(a, 1)
contains(a, 1)
)"));
        for(const wchar_t *name: {L"neg", L"pos", L"invert", L"get", L"store",
                                  L"delete", L"contains"})
        {
            SCOPED_TRACE(name);
            Block *entry = translate(name)->normal_entry_block();
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto call = calls.front().as<IndirectManagedCallInstruction>();
            ASSERT_EQ(code_for(name)->inline_caches.operator_caches[0].n_args,
                      call.arguments().size());
            EXPECT_EQ(call.dispatch_key().instruction_id(),
                      call.arguments()[0].instruction_id());
            if(call.arguments().size() == 3)
                EXPECT_EQ(entry->parameter_at(2).id(),
                          call.arguments()[2].instruction_id());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           OperatorRetryCapturesResultAndOriginalAccumulator)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    def __add__(self, other): return NotImplemented
class B:
    def __radd__(self, other): return 42
def add(x, y): return x + y
add(A(), B())
)"));
        ControlFlowGraph *graph = translate(L"add");
        Block *entry = graph->normal_entry_block();
        auto calls =
            instructions_of_kind(entry, InstructionKind::IndirectManagedCall);
        auto checks =
            instructions_of_kind(entry, InstructionKind::CheckNotImplemented);
        ASSERT_EQ(1u, calls.size());
        ASSERT_EQ(1u, checks.size());
        auto call = calls.front().as<IndirectManagedCallInstruction>();
        auto check = checks.front().as<CheckNotImplementedInstruction>();
        EXPECT_EQ(call.id(), check.call_result().instruction_id());
        auto retry = session.storage()
                         ->instruction(check.snapshot().instruction_id())
                         .as<SnapshotInstruction>();
        auto captured = retry.captured_values();
        const auto &order = *graph->bytecode_state_order();
        EXPECT_EQ(
            call.id(),
            captured[BytecodeStateOrder::AccumulatorPosition].instruction_id());
        EXPECT_EQ(call.arguments()[1].instruction_id(),
                  captured[order.saved_operand_position()].instruction_id());
        auto index =
            session.storage()
                ->instruction(
                    captured[order.continuation_position()].instruction_id())
                .as<ConstInstruction>();
        CodeObject *code = code_for(L"add");
        EXPECT_EQ(Value::from_smi(
                      code->inline_caches.operator_caches[0].resume_index),
                  index.constant());
        EXPECT_EQ(call.interpreter_return_pc_offset(),
                  retry.resume_pc_offset());
        EXPECT_EQ(Bytecode::CheckOperatorNotImplemented,
                  decode_instruction(*code, retry.resume_pc_offset())
                      .semantic_opcode());
        auto guards =
            instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
        ASSERT_EQ(2u, guards.size());
        for(Instruction guard: guards)
        {
            auto before =
                session.storage()
                    ->instruction(guard.as<ValidityCellGuardInstruction>()
                                      .snapshot()
                                      .instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(Bytecode::Add,
                      decode_instruction(*code, before.resume_pc_offset())
                          .semantic_opcode());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           ReflectedCallGuardsBeforeReorderingArguments)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    def __add__(self, other): return 1
class B(A):
    def __radd__(self, other): return 2
def add(x, y): return x + y
assert add(A(), B()) == 2
)"));
        Block *entry = translate(L"add")->normal_entry_block();
        auto guards =
            instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
        auto calls =
            instructions_of_kind(entry, InstructionKind::IndirectManagedCall);
        ASSERT_EQ(2u, guards.size());
        ASSERT_EQ(1u, calls.size());
        auto call = calls.front().as<IndirectManagedCallInstruction>();
        EXPECT_EQ(guards[1].id(), call.dispatch_key().instruction_id());
        EXPECT_EQ(guards[1].id(), call.arguments()[0].instruction_id());
        EXPECT_EQ(guards[0].id(), call.arguments()[1].instruction_id());
    }

    TEST_F(WarmCacheTranslationTest,
           ReflectingOperatorsWithImmediateInPlaceAndTernaryOperands)
    {
        ASSERT_NO_FATAL_FAILURE(execute_trusted(LR"(
class A:
    def __floordiv__(self, other): return other
    def __imatmul__(self, other): return self
    def __pow__(self, other, modulus): return NotImplemented
class B:
    def __rpow__(self, other, modulus): return modulus
def divide(x): return x // 3
def inplace(x, y):
    x @= y
    return x
def modular(x, y, z): return __clover_ternary_pow__(x, y, z)
divide(A())
inplace(A(), B())
modular(A(), B(), 7)
)"));
        for(const wchar_t *name: {L"divide", L"inplace", L"modular"})
        {
            SCOPED_TRACE(name);
            const bool ternary = std::wstring_view(name) == L"modular";
            ControlFlowGraph *graph = translate(name);
            Block *entry = graph->normal_entry_block();
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            auto checks = instructions_of_kind(
                entry, InstructionKind::CheckNotImplemented);
            ASSERT_EQ(1u, calls.size());
            ASSERT_EQ(1u, checks.size());
            auto args =
                calls.front().as<IndirectManagedCallInstruction>().arguments();
            ASSERT_EQ(ternary ? 3u : 2u, args.size());
            auto check = checks.front().as<CheckNotImplementedInstruction>();
            auto snapshot = session.storage()
                                ->instruction(check.snapshot().instruction_id())
                                .as<SnapshotInstruction>();
            EXPECT_EQ(
                ternary ? Bytecode::CheckTernaryOperatorNotImplemented
                        : Bytecode::CheckOperatorNotImplemented,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
            auto saved =
                snapshot.captured_values()[graph->bytecode_state_order()
                                               ->saved_operand_position()];
            size_t operand =
                std::wstring_view(name) == L"divide" ? 0 : args.size() - 1;
            EXPECT_EQ(args[operand].instruction_id(), saved.instruction_id());
            if(ternary)
                EXPECT_EQ(entry->parameter_at(2).id(), saved.instruction_id());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           TrustedCallUsesResolvedEffectsWithoutRegistration)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def index(o, k): return o[k]
def string(o, k): return o[k]
def byte(o, k): return o[k]
def mapping(o, k): return o[k]
def put(o, k, v): o[k] = v
def big_add(o, k): return o + k
def immediate(o): return o + 2
index((7,), 0)
string("abc", 0)
byte(b"abc", 0)
mapping({"a": 1}, "a")
put({}, "a", 1)
big_add(2 ** 80, 2)
immediate(2 ** 80)
)"));
        using E = TrustedHandlerEffects;
        auto check = [&](const wchar_t *name, E effects) {
            SCOPED_TRACE(name);
            auto calls =
                instructions_of_kind(translate(name)->normal_entry_block(),
                                     InstructionKind::NativeCall);
            ASSERT_EQ(1u, calls.size());
            EXPECT_EQ(
                effects,
                calls.front().as<NativeCallInstruction>().target().effects);
        };
        check(L"index", E::MayRaise);
        check(L"string", E::MayRaise | E::Allocate);
        check(L"byte", E::MayRaise);
        check(L"mapping", E::MayRaise);
        check(L"put", E::MutateExistingObjects | E::Allocate);
        check(L"big_add", E::Allocate | E::MayRaise);

        Block *entry = translate(L"immediate")->normal_entry_block();
        auto calls = instructions_of_kind(entry, InstructionKind::NativeCall);
        ASSERT_EQ(1u, calls.size());
        auto args = calls.front().as<NativeCallInstruction>().arguments();
        ASSERT_EQ(2u, args.size());
        EXPECT_EQ(Value::from_smi(2),
                  session.storage()
                      ->instruction(args[1].instruction_id())
                      .as<ConstInstruction>()
                      .constant());
        EXPECT_TRUE(instructions_of_kind(entry, InstructionKind::InlineTagGuard)
                        .empty());
    }

    TEST_F(WarmCacheTranslationTest, FoldsDefaultsFromConstructorThunk)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class C:
    def __init__(self, x=41): self.x = x
def caller(cls): return cls()
caller(C)
)"));
        Block *entry = translate(L"caller")->normal_entry_block();
        auto calls =
            instructions_of_kind(entry, InstructionKind::IndirectManagedCall);
        ASSERT_EQ(1u, calls.size());
        auto call = calls.front().as<IndirectManagedCallInstruction>();
        ASSERT_EQ(1u, call.arguments().size());
        auto value = session.storage()->instruction(
            call.arguments()[0].instruction_id());
        ASSERT_EQ(InstructionKind::Const, value.kind());
        EXPECT_EQ(Value::from_smi(41), value.as<ConstInstruction>().constant());
    }

    TEST_F(WarmCacheTranslationTest, MethodCallDefersAdaptationAndLocalCatch)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    def variadic(self, *args): return args
    def plain(self): return 2
def variadic(obj): return obj.variadic()
def protected(obj):
    try: return obj.plain()
    except ValueError: return 3
a = A()
variadic(a)
protected(a)
)"));
        for(const wchar_t *name: {L"variadic", L"protected"})
        {
            SCOPED_TRACE(name);
            Block *entry = translate(name)->normal_entry_block();
            auto resumes = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, resumes.size());
            auto resume = resumes.front().as<ResumeInInterpreterInstruction>();
            auto snapshot =
                session.storage()
                    ->instruction(resume.snapshot().instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(
                Bytecode::CallMethodPositional,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
        }
    }

    TEST_F(WarmCacheTranslationTest, UnsupportedMethodReadsResumeAtLoad)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def free(): return 5
class A:
    static = staticmethod(free)
    prop = property(lambda self: free)
a = A()
def cold(obj): return obj.static()
def getter(obj): return obj.prop()
def value(obj): return obj.static
getter(a)
value(a)
)"));
        for(const wchar_t *name: {L"cold", L"getter", L"value"})
        {
            SCOPED_TRACE(name);
            Block *entry = translate(name)->normal_entry_block();
            auto resumes = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, resumes.size());
            auto resume = resumes.front().as<ResumeInInterpreterInstruction>();
            auto snapshot =
                session.storage()
                    ->instruction(resume.snapshot().instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(
                std::wstring_view(name) == L"value" ? Bytecode::LoadAttr
                                                    : Bytecode::LoadMethod,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
        }
    }

    TEST_F(WarmCacheTranslationTest, AttributeReadGuardsShapeAndLookupAtLoad)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    shared = 17
    def method(self): return 5
a = A()
a.x = 42
def own(obj): return obj.x
def inherited(obj): return obj.shared
def constant(obj): return obj.__class__
def cold(obj): return obj.x
def bound(obj): return obj.method
own(a)
inherited(a)
constant(a)
bound(a)
)"));
        for(const wchar_t *name: {L"own", L"inherited", L"constant"})
        {
            SCOPED_TRACE(name);
            CodeObject *code = code_for(name);
            const auto &cache = code->inline_caches.attribute_read_caches.at(0);
            ControlFlowGraph *graph = translate(name);
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            Block *entry = graph->normal_entry_block();
            auto shapes = instructions_of_kind(
                entry, InstructionKind::PointerAndShapeGuard);
            auto cells =
                instructions_of_kind(entry, InstructionKind::ValidityCellGuard);
            ASSERT_EQ(1u, shapes.size());
            ASSERT_EQ(1u, cells.size());
            auto shape = shapes.front().as<ShapeGuardInstruction>();
            auto cell = cells.front().as<ValidityCellGuardInstruction>();
            EXPECT_EQ(cache.receiver_shape, shape.expected_shape());
            EXPECT_EQ(cache.lookup_validity_cell, cell.validity());
            EXPECT_EQ(shape.snapshot().instruction_id(),
                      cell.snapshot().instruction_id());
            auto snapshot = session.storage()
                                ->instruction(shape.snapshot().instruction_id())
                                .as<SnapshotInstruction>();
            EXPECT_EQ(Bytecode::LoadAttr,
                      decode_instruction(*code, snapshot.resume_pc_offset())
                          .semantic_opcode());
            EXPECT_TRUE(instructions_of_kind(
                            entry, InstructionKind::ResumeInInterpreter)
                            .empty());
            if(cache.plan.kind == AttributeReadPlanKind::ReceiverSlot)
            {
                InstructionKind kind =
                    cache.plan.storage_location.kind == StorageKind::Inline
                        ? InstructionKind::LoadInlineSlot
                        : InstructionKind::LoadOverflowSlot;
                auto loads = instructions_of_kind(entry, kind);
                ASSERT_EQ(1u, loads.size());
                EXPECT_EQ(cache.plan.storage_location.physical_idx,
                          loads.front().as<LoadSlotInstruction>().slot_index());
            }
        }
        for(const wchar_t *name: {L"cold", L"bound"})
        {
            Block *entry = translate(name)->normal_entry_block();
            EXPECT_EQ(1u, instructions_of_kind(
                              entry, InstructionKind::ResumeInInterpreter)
                              .size());
        }
    }

    TEST_F(WarmCacheTranslationTest, AttributeStoreProtectsPhysicalOwner)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class A:
    shared = 0
a = A()
a.x = 1
for i in range(32):
    setattr(a, "pad" + str(i), i)
a.last = 2
def first(obj, v): obj.x = v
def last(obj, v): obj.last = v
def cold(obj, v): obj.x = v
def add(obj, v): obj.new = v
def on_class(obj, v): obj.shared = v
on_class(A, 3)
add(A(), 4)
first(a, 5)
last(a, 6)
)"));
        for(const wchar_t *name: {L"first", L"last"})
        {
            SCOPED_TRACE(name);
            CodeObject *code = code_for(name);
            const auto &cache =
                code->inline_caches.attribute_mutation_caches.at(0);
            auto *graph = translate(name);
            ASSERT_TRUE(optimize_core_ir(session, *graph));
            Block *entry = graph->normal_entry_block();
            bool overflow = cache.plan.storage_kind == StorageKind::Overflow;
            EXPECT_EQ(std::wstring_view(name) == L"last", overflow);
            auto stores = instructions_of_kind(
                entry, overflow ? InstructionKind::StoreOverflowSlot
                                : InstructionKind::StoreInlineSlot);
            ASSERT_EQ(1u, stores.size());
            auto store = stores.front().as<StoreSlotInstruction>();
            EXPECT_EQ(cache.plan.physical_idx, store.slot_index());
            auto definition = [&](TaggedValueRef v) {
                return session.storage()->instruction(v.instruction_id());
            };
            auto barrier = definition(store.base())
                               .as<WriteBarrierChildFirstInstruction>();
            EXPECT_EQ(store.value().instruction_id(),
                      barrier.child().instruction_id());
            Instruction owner = definition(barrier.owner());
            if(overflow)
                owner = definition(
                    owner.as<LoadOverflowStorageInstruction>().base());
            auto cell = owner.as<ValidityCellGuardInstruction>();
            auto shape =
                definition(cell.value()).as<PointerAndShapeGuardInstruction>();
            EXPECT_EQ(cache.receiver_shape, shape.expected_shape());
            EXPECT_EQ(cache.lookup_validity_cell, cell.validity());
            EXPECT_EQ(shape.snapshot().instruction_id(),
                      cell.snapshot().instruction_id());
            auto snapshot = session.storage()
                                ->instruction(cell.snapshot().instruction_id())
                                .as<SnapshotInstruction>();
            EXPECT_EQ(Bytecode::StoreAttr,
                      decode_instruction(*code, snapshot.resume_pc_offset())
                          .semantic_opcode());
        }
        for(const wchar_t *name: {L"cold", L"add", L"on_class"})
        {
            SCOPED_TRACE(name);
            Block *entry = translate(name)->normal_entry_block();
            EXPECT_EQ(1u, instructions_of_kind(
                              entry, InstructionKind::ResumeInInterpreter)
                              .size());
        }
    }

    TEST_F(WarmCacheTranslationTest, GlobalOverflowUsesStorageRelativeIndex)
    {
        std::wstring source;
        for(uint32_t i = 0; i < ModuleObject::module_inline_storage_slot_count;
            ++i)
            source += L"padding" + std::to_wstring(i) + L" = 0\n";
        source += L"x = 42\ndef read(): return x\nread()\n";
        ASSERT_NO_FATAL_FAILURE(execute(source.c_str()));
        const auto &cache =
            code_for(L"read")->inline_caches.module_global_read_caches[0];
        ASSERT_EQ(StorageKind::Overflow, cache.slot.storage_location.kind);
        Block *entry = translate(L"read")->normal_entry_block();
        auto loads =
            instructions_of_kind(entry, InstructionKind::LoadOverflowSlot);
        ASSERT_EQ(1u, loads.size());
        auto load = loads.front().as<LoadOverflowSlotInstruction>();
        EXPECT_EQ(cache.slot.storage_location.physical_idx, load.slot_index());
        auto storage = session.storage()
                           ->instruction(load.base().instruction_id())
                           .as<LoadOverflowStorageInstruction>();
        EXPECT_EQ(InstructionKind::ValidityCellGuard,
                  session.storage()
                      ->instruction(storage.base().instruction_id())
                      .kind());
    }

    TEST_F(WarmCacheTranslationTest, ColdAndInvalidGlobalReadsResumeBeforeLoad)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
x = 42
def cold(): return x
def stale(): return x
stale()
del x
)"));
        for(const wchar_t *name: {L"cold", L"stale"})
        {
            Block *entry = translate(name)->normal_entry_block();
            auto resumes = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, resumes.size());
            auto resume = resumes.front().as<ResumeInInterpreterInstruction>();
            auto snapshot =
                session.storage()
                    ->instruction(resume.snapshot().instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(
                Bytecode::LdaGlobal,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
        }
    }

    TEST_F(WarmCacheTranslationTest,
           UsesExactCompiledTargetOnlyWithoutFreeVariables)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def caller(f, a, b): return f(b, a)
def globals(x, y=2): return x
def make(z):
    def closure(x, y): return z
    return closure
def closed(f, a, b): return f(b, a)
caller(globals, 1, 2)
inner = make(3)
closed(inner, 1, 2)
)"));
        auto check_indirect = [&](const wchar_t *name) {
            Block *entry = translate(name)->normal_entry_block();
            auto calls = instructions_of_kind(
                entry, InstructionKind::IndirectManagedCall);
            ASSERT_EQ(1u, calls.size());
            auto call = calls.front().as<IndirectManagedCallInstruction>();
            EXPECT_EQ(call.dispatch_key().instruction_id(),
                      call.function().instruction_id());
            EXPECT_EQ(InstructionKind::ValueGuard,
                      session.storage()
                          ->instruction(call.dispatch_key().instruction_id())
                          .kind());
        };
        check_indirect(L"caller");
        // Publish non-executable targets only after warming the real caches.
        auto target = test_support::make_compiled_target(*thread);
        code_for(L"globals")->publish_jit_code(target.get());
        auto closure = test_support::make_compiled_target(*thread);
        code_for(L"inner")->publish_jit_code(closure.get());
        check_indirect(L"closed");

        ControlFlowGraph *graph = translate(L"caller");
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        Block *entry = graph->normal_entry_block();
        auto guards = instructions_of_kind(entry, InstructionKind::ValueGuard);
        auto calls =
            instructions_of_kind(entry, InstructionKind::DirectManagedCall);
        ASSERT_EQ(1u, guards.size());
        ASSERT_EQ(1u, calls.size());
        auto call = calls.front().as<DirectManagedCallInstruction>();
        EXPECT_EQ(guards.front().id(), call.dispatch_key().instruction_id());
        EXPECT_EQ(target.get(), call.compiled_target());
        ASSERT_EQ(2u, call.arguments().size());
        EXPECT_EQ(entry->parameter_at(2).id(),
                  call.arguments()[0].instruction_id());
        EXPECT_EQ(entry->parameter_at(1).id(),
                  call.arguments()[1].instruction_id());
        auto snapshot = session.storage()
                            ->instruction(guards.front()
                                              .as<ValueGuardInstruction>()
                                              .snapshot()
                                              .instruction_id())
                            .as<SnapshotInstruction>();
        BytecodeInstruction site = decode_instruction(
            *code_for(L"caller"), snapshot.resume_pc_offset());
        EXPECT_EQ(Bytecode::CallPositional, site.semantic_opcode());
        EXPECT_EQ(site.next_pc_offset(), call.interpreter_return_pc_offset());
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_TRUE(eliminate_dead_code(session, *graph));
        EXPECT_EQ(1u, instructions_of_kind(
                          entry, InstructionKind::ValueGuardWithSideExit)
                          .size());
    }

    TEST_F(WarmCacheTranslationTest,
           GuardsClassAndValidityBeforeCallingConstructorThunk)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
class C: pass
def caller(f): return f()
caller(C)
)"));
        const auto &cache =
            code_for(L"caller")->inline_caches.function_call_caches[0];
        ControlFlowGraph *graph = translate(L"caller");
        ASSERT_TRUE(optimize_core_ir(session, *graph));
        Block *entry = graph->normal_entry_block();
        auto calls =
            instructions_of_kind(entry, InstructionKind::IndirectManagedCall);
        ASSERT_EQ(1u, calls.size());
        auto call = calls.front().as<IndirectManagedCallInstruction>();
        auto definition = [&](auto ref) {
            return session.storage()->instruction(ref.instruction_id());
        };
        auto validity =
            definition(call.dispatch_key()).as<ValidityCellGuardInstruction>();
        auto identity =
            definition(validity.value()).as<ValueGuardInstruction>();
        EXPECT_EQ(identity.snapshot().instruction_id(),
                  validity.snapshot().instruction_id());
        EXPECT_EQ(cache.guard.validity_cell, validity.validity());
        EXPECT_EQ(cache.guard.identity, definition(identity.expected())
                                            .as<ConstInstruction>()
                                            .constant()
                                            .as.ptr);
        EXPECT_EQ(
            Value::from_oop(cache.function),
            definition(call.function()).as<ConstInstruction>().constant());
        EXPECT_TRUE(call.arguments().empty());
        ASSERT_TRUE(lower_to_machine_ssa(session, *graph));
        ASSERT_TRUE(eliminate_dead_code(session, *graph));
        EXPECT_EQ(1u, instructions_of_kind(
                          entry, InstructionKind::ValidityCellGuardWithSideExit)
                          .size());
    }

    TEST_F(WarmCacheTranslationTest,
           RaisingComparisonWithLocalCatchResumesBeforeOperator)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def compare(a, b):
    try: return a < b
    except ValueError: return False
compare([1], [2])
)"));
        Block *entry = translate(L"compare")->normal_entry_block();
        EXPECT_TRUE(
            instructions_of_kind(entry, InstructionKind::NativeCall).empty());
        const auto resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        ASSERT_EQ(1u, resumes.size());
        const auto resume =
            resumes.front().as<ResumeInInterpreterInstruction>();
        const auto snapshot =
            session.storage()
                ->instruction(resume.snapshot().instruction_id())
                .as<SnapshotInstruction>();
        EXPECT_EQ(Bytecode::TestLess,
                  decode_instruction(*code_for(L"compare"),
                                     snapshot.resume_pc_offset())
                      .semantic_opcode());
    }

    TEST_F(WarmCacheTranslationTest,
           DefersUnsupportedAndProtectedCallsBeforeExecution)
    {
        ASSERT_NO_FATAL_FAILURE(execute(LR"(
def cold(f): return f()
def variadic(f): return f()
def shape(f): return f()
def protected(f):
    try: return f()
    except ValueError: return 0
def get_globals(f): return f()
def get_locals(f): return f()
def collect(*args): return args
class Callable:
    def __call__(self): return 1
variadic(collect)
shape(Callable())
def plain(): return 1
protected(plain)
get_globals(globals)
try: get_locals(locals)
except NotImplementedError: pass
)"));
        for(const wchar_t *name: {L"cold", L"variadic", L"shape", L"protected",
                                  L"get_globals", L"get_locals"})
        {
            SCOPED_TRACE(name);
            Block *entry = translate(name)->normal_entry_block();
            auto resumes = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, resumes.size());
            auto resume = resumes.front().as<ResumeInInterpreterInstruction>();
            auto snapshot =
                session.storage()
                    ->instruction(resume.snapshot().instruction_id())
                    .as<SnapshotInstruction>();
            EXPECT_EQ(
                Bytecode::CallPositional,
                decode_instruction(*code_for(name), snapshot.resume_pc_offset())
                    .semantic_opcode());
        }
    }

    TEST(JitCoreBytecodeTranslator,
         ExpandedCallsResumeInInterpreterWithTransportInputs)
    {
        for(bool method_call: {false, true})
        {
            test::VmTestContext context;
            ThreadState::ActivationScope activation(context.thread());
            Scope *scope = context.vm().make_immortal_internal_raw<Scope>(
                context.thread(), nullptr);
            auto name = context.vm().get_or_create_interned_string_value(
                L"<expanded-fallback>");
            CodeObjectBuilder code(&context.vm(), nullptr,
                                   context.vm().global_builtins_module(), scope,
                                   name);
            CompilationSession session(*context.thread());
            auto graph_builder = GraphBuilder::core(session);
            code.configure_positional_function(method_call ? 4 : 3);
            uint32_t call_pc;
            {
                CodeObjectBuilder::TemporaryReg args(code, code.n_parameters());
                for(uint32_t i = 0; i < args.size(); ++i)
                    code.emit_mov(0, args[i], parameter_register(i)).value();
                call_pc =
                    method_call
                        ? code.emit_call_method_expanded(0, args[0], args[2])
                              .value()
                        : code.emit_call_expanded(0, args[0], args[1]).value();
            }
            code.emit_return(0).value();
            CoreBytecodeTranslator translator(
                context.vm(), *code.finalize().value(), graph_builder);
            ControlFlowGraph *graph = translator.translate();
            Block *entry = graph->normal_entry_block();
            auto snapshots =
                instructions_of_kind(entry, InstructionKind::Snapshot);
            auto resumes = instructions_of_kind(
                entry, InstructionKind::ResumeInInterpreter);
            ASSERT_EQ(1u, snapshots.size());
            ASSERT_EQ(1u, resumes.size());
            EXPECT_EQ(
                call_pc,
                snapshots.front().as<SnapshotInstruction>().resume_pc_offset());
            EXPECT_EQ(graph->bytecode_state_order()->snapshot_size(),
                      snapshots.front()
                          .as<SnapshotInstruction>()
                          .captured_values()
                          .size());
            EXPECT_TRUE(resumes.front().is_block_terminator());
        }
    }

    TEST(JitCoreBytecodeTranslator,
         UnsupportedSequentialInstructionSnapshotsAndTerminatesBlock)
    {
        TranslatorFixture fixture;
        fixture.code_builder.emit_lda_smi(0, 7).value();
        fixture.code_builder.emit_check_init_returned_none(0).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        std::vector<Instruction> resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        std::vector<Instruction> not_present =
            instructions_of_kind(entry, InstructionKind::NotPresent);
        ASSERT_EQ(1u, snapshots.size());
        ASSERT_EQ(1u, resumes.size());
        ASSERT_EQ(4u, not_present.size());

        SnapshotInstruction snapshot =
            snapshots.front().as<SnapshotInstruction>();
        EXPECT_EQ(5u, snapshot.resume_pc_offset());
        ASSERT_EQ(graph->bytecode_state_order()->snapshot_size(),
                  snapshot.captured_values().size());
        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(1u, constants.size());
        EXPECT_EQ(constants.front().id(),
                  snapshot.captured_values()[0].instruction_id());
        EXPECT_EQ(snapshot.id(), resumes.front()
                                     .as<ResumeInInterpreterInstruction>()
                                     .snapshot()
                                     .instruction_id());
        EXPECT_EQ(resumes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1).id());
        EXPECT_TRUE(resumes.front().is_block_terminator());
        EXPECT_TRUE(entry->block_successor_edges().empty());
    }

    TEST(JitCoreBytecodeTranslator,
         EntryParameterAliasesIntoCompleteSnapshotState)
    {
        TranslatorFixture fixture;
        fixture.code_builder.n_parameters() = 1;
        fixture.code_builder.n_positional_parameters() = 1;
        fixture.code_builder.emit_ldar(0, parameter_register(0)).value();
        fixture.code_builder.emit_to_bool(0).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        ASSERT_EQ(1u + FrameAboveFpSlots, entry->parameters().size());
        Instruction parameter = entry->parameter_at(0);
        EXPECT_EQ(InstructionKind::Parameter, parameter.kind());
        EXPECT_EQ(InstructionKind::ParameterPointer,
                  entry->parameter_at(1).kind());
        EXPECT_EQ(InstructionKind::ParameterPointer,
                  entry->parameter_at(2).kind());
        std::vector<Instruction> snapshots =
            instructions_of_kind(entry, InstructionKind::Snapshot);
        ASSERT_EQ(1u, snapshots.size());
        ProgramValueRefRange captured =
            snapshots.front().as<SnapshotInstruction>().captured_values();
        ASSERT_EQ(graph->bytecode_state_order()->snapshot_size(),
                  captured.size());
        EXPECT_EQ(parameter.id(), captured[0].instruction_id());
        EXPECT_EQ(parameter.id(), captured[1].instruction_id());
        const BytecodeStateOrder &state_order =
            graph->bytecode_state_order().value();
        for(int32_t frame_offset = FrameHeaderPreviousFpOffset;
            frame_offset <= FrameHeaderCompiledReturnPcOffset; ++frame_offset)
        {
            EXPECT_EQ(
                entry
                    ->parameter_at(
                        1 + size_t(frame_offset - FrameHeaderPreviousFpOffset))
                    .id(),
                captured[state_order.position_for_frame_offset(frame_offset)]
                    .instruction_id());
        }
    }

    TEST(JitCoreBytecodeTranslator,
         UnsupportedConditionalSnapshotsAndTerminatesBlock)
    {
        TranslatorFixture fixture;
        JumpTarget jump_target(&fixture.code_builder);
        fixture.code_builder.emit_lda_smi(0, 7).value();
        fixture.code_builder.emit_jump_if_equal_smi(0, 7, jump_target).value();
        fixture.code_builder.emit_lda_smi(0, 1).value();
        fixture.code_builder.emit_return(0).value();
        jump_target.resolve().value();
        fixture.code_builder.emit_lda_smi(0, 2).value();
        fixture.code_builder.emit_return(0).value();

        ControlFlowGraph *graph = fixture.translate();
        Block *entry = graph->normal_entry_block();
        std::vector<Instruction> resumes =
            instructions_of_kind(entry, InstructionKind::ResumeInInterpreter);
        ASSERT_EQ(1u, resumes.size());
        EXPECT_EQ(resumes.front().id(),
                  entry->instruction_at(entry->instructions().size() - 1).id());
        EXPECT_TRUE(resumes.front().is_block_terminator());
        EXPECT_TRUE(entry->block_successor_edges().empty());

        std::vector<Instruction> constants =
            instructions_of_kind(entry, InstructionKind::Const);
        ASSERT_EQ(1u, constants.size());
    }

}  // namespace cl::jit
