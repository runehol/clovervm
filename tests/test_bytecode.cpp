#include "builtin_types/dict.h"
#include "builtin_types/list.h"
#include "builtin_types/str.h"
#include "bytecode/bytecode.h"
#include "bytecode/bytecode_decoder.h"
#include "bytecode/bytecode_instruction.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "memory/root.h"
#include "test_helpers.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <memory>
#include <string_view>
#include <vector>

using namespace cl;

namespace
{
    using UnsupportedHandler = Value (*)(ThreadState *);
    using QuaternaryHandler = Value (*)(ThreadState *, Value, Value, Value,
                                        Value);

    static_assert(is_trusted_handler_function_v<UnaryHandler>);
    static_assert(is_trusted_handler_function_v<BinaryHandler>);
    static_assert(is_trusted_handler_function_v<TernaryHandler>);
    static_assert(!is_trusted_handler_function_v<UnsupportedHandler>);
    static_assert(!is_trusted_handler_function_v<QuaternaryHandler>);
    static_assert(trusted_handler_arity(static_cast<UnaryHandler>(nullptr)) ==
                  TrustedHandlerArity::Unary);
    static_assert(trusted_handler_arity(static_cast<BinaryHandler>(nullptr)) ==
                  TrustedHandlerArity::Binary);
    static_assert(trusted_handler_arity(static_cast<TernaryHandler>(nullptr)) ==
                  TrustedHandlerArity::Ternary);

    BytecodeInstruction find_instruction(const CodeObject &code_object,
                                         Bytecode encoded_opcode)
    {
        for(uint32_t pc_offset = 0; pc_offset < code_object.size();)
        {
            BytecodeInstruction instruction =
                decode_instruction(code_object, pc_offset);
            if(instruction.encoded_opcode() == encoded_opcode)
            {
                return instruction;
            }
            pc_offset = instruction.next_pc_offset();
        }
        ADD_FAILURE() << "instruction not found: "
                      << bytecode_name(encoded_opcode);
        return {};
    }

    const BytecodeBlock &find_block(const BytecodeDecoder &decoder,
                                    uint32_t start_pc_offset)
    {
        for(const BytecodeBlock &block: decoder.blocks())
        {
            if(block.start_pc_offset() == start_pc_offset)
            {
                return block;
            }
        }
        ADD_FAILURE() << "block not found at offset " << start_pc_offset;
        return decoder.blocks().front();
    }
}  // namespace

TEST(BytecodeFormat, every_opcode_has_authoritative_metadata)
{
    for(size_t idx = 0; idx < size_t(Bytecode::Invalid); ++idx)
    {
        Bytecode opcode = Bytecode(idx);
        const BytecodeInfo &info = bytecode_info(opcode);
        EXPECT_TRUE(is_valid_bytecode(opcode));
        EXPECT_FALSE(std::string_view(info.name).empty());
        EXPECT_NE(BytecodeFormat::Invalid, info.format);
        EXPECT_NE(BytecodeControlFlow::Invalid, info.control_flow);
        EXPECT_GT(info.length(), 0);
    }

    const BytecodeInfo &invalid = bytecode_info(Bytecode::Invalid);
    EXPECT_FALSE(is_valid_bytecode(Bytecode::Invalid));
    EXPECT_EQ("Invalid", std::string_view(invalid.name));
    EXPECT_EQ(BytecodeFormat::Invalid, invalid.format);
    EXPECT_EQ(BytecodeControlFlow::Invalid, invalid.control_flow);
    EXPECT_EQ(0, invalid.length());
}

TEST(BytecodeFormat, representative_operand_formats_have_expected_lengths)
{
    EXPECT_EQ(1, bytecode_length(Bytecode::LdaNone));
    EXPECT_EQ(2, bytecode_length(Bytecode::LdaConstant));
    EXPECT_EQ(3, bytecode_length(Bytecode::Mov));
    EXPECT_EQ(4, bytecode_length(Bytecode::LoadAttr));
    EXPECT_EQ(8, bytecode_length(Bytecode::CallKeyword));
    EXPECT_EQ(7, bytecode_length(Bytecode::DictInsertNew));
    EXPECT_EQ(4, bytecode_length(Bytecode::LShiftSmi));
    EXPECT_EQ(3, bytecode_length(Bytecode::Contains));
    EXPECT_EQ(1, bytecode_length(Bytecode::CheckOperatorNotImplemented));
}

TEST(BytecodeFormat, control_flow_metadata_identifies_jump_operands)
{
    struct TestCase
    {
        Bytecode opcode;
        BytecodeControlFlow control_flow;
        int8_t jump_offset;
    };

    constexpr TestCase test_cases[] = {
        {Bytecode::LdaNone, BytecodeControlFlow::Sequential, -1},
        {Bytecode::Jump, BytecodeControlFlow::UnconditionalJump, 1},
        {Bytecode::LoopJump, BytecodeControlFlow::UnconditionalJump, 1},
        {Bytecode::LoopJumpIfTrue, BytecodeControlFlow::ConditionalJump, 3},
        {Bytecode::LoopJumpIfFalse, BytecodeControlFlow::ConditionalJump, 3},
        {Bytecode::JumpIfTrue, BytecodeControlFlow::ConditionalJump, 3},
        {Bytecode::JumpIfEqualSmi, BytecodeControlFlow::ConditionalJump, 2},
        {Bytecode::ForIter, BytecodeControlFlow::ConditionalJump, 2},
        {Bytecode::BuildClass, BytecodeControlFlow::Terminator, -1},
        {Bytecode::Return, BytecodeControlFlow::Terminator, -1},
        {Bytecode::RaiseUnwind, BytecodeControlFlow::Terminator, -1},
    };

    for(const TestCase &test_case: test_cases)
    {
        const BytecodeInfo &info = bytecode_info(test_case.opcode);
        EXPECT_EQ(test_case.control_flow, info.control_flow);
        EXPECT_EQ(test_case.jump_offset, info.relative_jump_operand_offset());
    }
}

TEST(BytecodeFormat, operator_continuations_have_explicit_roles)
{
    EXPECT_EQ(BytecodeCompoundRole::BinaryOperator,
              bytecode_info(Bytecode::Add).compound_role);
    EXPECT_EQ(BytecodeCompoundRole::TernaryOperator,
              bytecode_info(Bytecode::TernaryPow).compound_role);
    EXPECT_EQ(
        BytecodeCompoundRole::BinaryOperatorContinuation,
        bytecode_info(Bytecode::CheckOperatorNotImplemented).compound_role);
    EXPECT_EQ(BytecodeCompoundRole::TernaryOperatorContinuation,
              bytecode_info(Bytecode::CheckTernaryOperatorNotImplemented)
                  .compound_role);
    EXPECT_EQ(BytecodeCompoundRole::None,
              bytecode_info(Bytecode::Contains).compound_role);
}

TEST(BytecodeFormat, compact_register_opcodes_remain_contiguous)
{
    EXPECT_EQ(n_fastpath_ldar_star,
              int32_t(Bytecode::Ldar15) - int32_t(Bytecode::Ldar0) + 1);
    EXPECT_EQ(n_fastpath_ldar_star,
              int32_t(Bytecode::Star15) - int32_t(Bytecode::Star0) + 1);
    EXPECT_EQ(int32_t(Bytecode::Ldar15) + 1, int32_t(Bytecode::Star0));
}

TEST(BytecodeInstruction, compact_register_forms_are_normalized)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"def f(x): return x\n"
                                                   L"f(1)\n");

    BytecodeInstruction instruction =
        find_instruction(*code_object, Bytecode::Star0);
    EXPECT_EQ(Bytecode::Star0, instruction.encoded_opcode());
    EXPECT_EQ(Bytecode::Star, instruction.semantic_opcode());
    ASSERT_EQ(1, instruction.operands().size());
    EXPECT_EQ(BytecodeOperandKind::Register, instruction.operands()[0].kind);
    ASSERT_EQ(1, instruction.sources().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              instruction.sources()[0].kind);
    ASSERT_EQ(1, instruction.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
              instruction.destinations()[0].kind);
    EXPECT_EQ(code_object->encode_reg(instruction.operands()[0].value),
              instruction.destinations()[0].frame_offset);
    EXPECT_LT(instruction.destinations()[0].frame_offset, 0);
}

TEST(BytecodeInstruction, compound_operator_exposes_continuation)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"1 << 4\n");

    BytecodeInstruction instruction =
        find_instruction(*code_object, Bytecode::LShiftSmi);
    ASSERT_TRUE(instruction.continuation_pc_offset().has_value());
    EXPECT_EQ(instruction.next_pc_offset() - 1,
              *instruction.continuation_pc_offset());
    EXPECT_EQ(instruction.pc_offset() + bytecode_length(Bytecode::LShiftSmi),
              instruction.next_pc_offset());
    EXPECT_EQ(nullptr, instruction.operator_cache());
    EXPECT_NE(instruction.operands().end(),
              std::find_if(
                  instruction.operands().begin(), instruction.operands().end(),
                  [](const BytecodeOperand &operand) {
                      return operand.kind == BytecodeOperandKind::OperatorCache;
                  }));
    ASSERT_EQ(1, instruction.sources().size());
    ASSERT_EQ(1, instruction.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              instruction.sources()[0].kind);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              instruction.destinations()[0].kind);

    BytecodeInstruction continuation =
        decode_instruction(*code_object, *instruction.continuation_pc_offset());
    EXPECT_EQ(Bytecode::CheckOperatorNotImplemented,
              continuation.encoded_opcode());
    EXPECT_FALSE(continuation.continuation_pc_offset().has_value());
    EXPECT_EQ(continuation.pc_offset() + 1, continuation.next_pc_offset());
}

TEST(BytecodeInstruction, range_loop_effects_are_uniform_and_rmw)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"for x in range(5):\n"
                                                   L"    pass\n");

    BytecodeInstruction prep =
        find_instruction(*code_object, Bytecode::ForPrepRange1);
    ASSERT_EQ(2, prep.operands().size());
    EXPECT_EQ(BytecodeOperandKind::RelativeJumpI16, prep.operands()[1].kind);
    EXPECT_EQ(10, prep.operands()[1].signed_value());
    ASSERT_TRUE(prep.jump_target_pc_offset().has_value());
    EXPECT_EQ(24, *prep.jump_target_pc_offset());
    ASSERT_EQ(2, prep.sources().size());
    ASSERT_EQ(2, prep.destinations().size());
    EXPECT_EQ(prep.sources()[0].frame_offset,
              prep.destinations()[0].frame_offset);
    EXPECT_EQ(prep.sources()[1].frame_offset,
              prep.destinations()[1].frame_offset);

    BytecodeInstruction iter =
        find_instruction(*code_object, Bytecode::ForIterRange1);
    ASSERT_EQ(2, iter.sources().size());
    ASSERT_EQ(2, iter.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
              iter.destinations()[0].kind);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              iter.destinations()[1].kind);

    BytecodeInstruction backedge =
        find_instruction(*code_object, Bytecode::LoopJump);
    ASSERT_TRUE(backedge.jump_target_pc_offset().has_value());
    EXPECT_LT(backedge.operands()[0].signed_value(), 0);
    EXPECT_EQ(14, *backedge.jump_target_pc_offset());
}

TEST(CallTargetGuard, matches_exact_identity_or_shape_with_a_valid_cell)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> objects(context.thread(),
                             context.run_file(L"([], [], {})"));
    ASSERT_TRUE(has_native_layout<Tuple>(objects.value()));
    Tuple *tuple = objects.value().get_ptr<Tuple>();
    Value first = tuple->item_unchecked(0);
    Value second = tuple->item_unchecked(1);
    Value other = tuple->item_unchecked(2);

    EXPECT_FALSE(CallTargetGuard{}.matches(Value::from_smi(0)));
    EXPECT_FALSE(CallTargetGuard{}.matches_shape(first, 1, 1));
    EXPECT_FALSE(CallTargetGuard{}.matches_exact(first, 1, UINT32_MAX));
    EXPECT_FALSE(
        CallTargetGuard{}.matches_exact(Value::from_smi(0), 1, 1, false));
    CallTargetGuard exact = CallTargetGuard::exact(first.get_ptr());
    EXPECT_EQ(CallTargetGuardKind::ExactCallable, exact.kind);
    EXPECT_TRUE(exact.matches(first));
    EXPECT_TRUE(exact.matches_exact(first, 1, 1));
    EXPECT_FALSE(exact.matches_exact(first, 2, 1));
    EXPECT_FALSE(exact.matches_exact(second, 1, 1));
    EXPECT_FALSE(exact.matches_shape(first, 1, 1));

    ValidityCell *cell = context.thread()->make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable);
    CallTargetGuard shape =
        CallTargetGuard::receiver_shape(first.get_ptr()->get_shape(), cell);
    EXPECT_EQ(CallTargetGuardKind::ReceiverShape, shape.kind);
    EXPECT_TRUE(shape.matches(first));
    EXPECT_TRUE(shape.matches_shape(first, 1, 1));
    EXPECT_FALSE(shape.matches_shape(first, 2, 1));
    EXPECT_TRUE(shape.matches_shape(second, 1, 1));
    EXPECT_FALSE(shape.matches_exact(first, 1, 1));
    EXPECT_FALSE(shape.matches_shape(other, 1, 1));
    EXPECT_FALSE(shape.matches_shape(Value::from_smi(0), 1, 1));

    exact = CallTargetGuard::exact(first.get_ptr(), cell);
    cell->invalidate();
    EXPECT_FALSE(exact.matches_exact(first, 1, 1));
    EXPECT_FALSE(shape.matches_shape(first, 1, 1));
}

TEST(KeywordCallInlineCache, copy_clones_keyword_destination_registers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    StackRoot<Value> target(context.thread(), context.run_file(L"[]"));
    ASSERT_TRUE(target.value().is_ptr());
    StackHeapRoot<ValidityCell> cell{
        context.thread(), context.thread()->make_internal_raw<ValidityCell>(
                              ValidityCellDependencyMutability::Mutable)};

    InlineCacheTables live_tables;
    live_tables.keyword_call_caches.emplace_back();
    KeywordCallInlineCache &live = live_tables.keyword_call_caches[0];
    live.receiver_binding = ReceiverBinding::PrependCallable;
    live.guard = CallTargetGuard::receiver_shape(
        target.value().get_ptr()->get_shape(), cell.get());
    live.n_kw_args = 3;
    live.keyword_dest_regs = std::make_unique<int8_t[]>(live.n_kw_args);
    live.keyword_dest_regs[0] = -1;
    live.keyword_dest_regs[1] = -2;
    live.keyword_dest_regs[2] = -3;

    InlineCacheTables snapshot_tables = live_tables;
    ASSERT_EQ(1, snapshot_tables.keyword_call_caches.size());
    const KeywordCallInlineCache &snapshot =
        snapshot_tables.keyword_call_caches[0];
    EXPECT_EQ(live.receiver_binding, snapshot.receiver_binding);
    EXPECT_EQ(live.guard.kind, snapshot.guard.kind);
    EXPECT_EQ(live.guard.identity, snapshot.guard.identity);
    EXPECT_EQ(live.guard.validity_cell, snapshot.guard.validity_cell);
    EXPECT_EQ(live.n_kw_args, snapshot.n_kw_args);
    ASSERT_NE(nullptr, snapshot.keyword_dest_regs);
    EXPECT_NE(live.keyword_dest_regs.get(), snapshot.keyword_dest_regs.get());
    EXPECT_EQ(-1, snapshot.keyword_dest_regs[0]);
    EXPECT_EQ(-2, snapshot.keyword_dest_regs[1]);
    EXPECT_EQ(-3, snapshot.keyword_dest_regs[2]);

    live.keyword_dest_regs[1] = -4;
    EXPECT_EQ(-2, snapshot.keyword_dest_regs[1]);
}

TEST(BytecodeDecoder, exposes_entry_and_exception_handler_blocks)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"try:\n"
                                                   L"    raise ValueError\n"
                                                   L"except:\n"
                                                   L"    result = 7\n"
                                                   L"result\n");

    BytecodeDecoder decoder(*code_object);
    ASSERT_EQ(3, decoder.blocks().size());

    const BytecodeBlock &protected_block = find_block(decoder, 0);
    EXPECT_EQ(protected_block.id(), decoder.entry_block_id());
    EXPECT_EQ(7, protected_block.end_pc_offset());
    EXPECT_TRUE(protected_block.successors().empty());

    const BytecodeBlock &handler = find_block(decoder, 10);
    ASSERT_EQ(1, decoder.exception_handler_block_ids().size());
    EXPECT_EQ(handler.id(), decoder.exception_handler_block_ids()[0]);
    ASSERT_EQ(1, handler.successors().size());
    EXPECT_EQ(find_block(decoder, 19).id(), handler.successors()[0]);

    const BytecodeBlock &join = find_block(decoder, 19);
    EXPECT_EQ(1, join.predecessors().size());
}

TEST(BytecodeDecoder, discards_unreachable_implicit_return)
{
    test::VmTestContext context;
    CodeObject *module_code = context.compile_file(L"def identity(value):\n"
                                                   L"    return value\n");
    CodeObject *function_code =
        module_code->constant_table[0].value().get_ptr<CodeObject>();

    BytecodeDecoder decoder(*function_code);

    ASSERT_EQ(1, decoder.blocks().size());
    EXPECT_EQ(0, decoder.blocks().front().start_pc_offset());
    EXPECT_TRUE(decoder.blocks().front().predecessors().empty());
    EXPECT_TRUE(decoder.blocks().front().successors().empty());
}

TEST(BytecodeDecoder, exception_spans_do_not_split_blocks)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"1\n2\n3\n4\n");

    std::vector<uint32_t> instruction_offsets;
    for(uint32_t pc_offset = 0; pc_offset < code_object->size();)
    {
        instruction_offsets.push_back(pc_offset);
        pc_offset =
            decode_instruction(*code_object, pc_offset).next_pc_offset();
    }
    ASSERT_GE(instruction_offsets.size(), 4);

    uint32_t span_start = instruction_offsets[1];
    uint32_t span_end = instruction_offsets[2];
    uint32_t handler = instruction_offsets[3];
    code_object->exception_table.push_back({span_start, span_end, handler});

    BytecodeDecoder decoder(*code_object);
    ASSERT_EQ(2, decoder.blocks().size());
    EXPECT_EQ(0, decoder.blocks()[0].start_pc_offset());
    EXPECT_EQ(handler, decoder.blocks()[1].start_pc_offset());
    ASSERT_EQ(1, decoder.exception_handler_block_ids().size());
    EXPECT_EQ(decoder.blocks()[1].id(),
              decoder.exception_handler_block_ids()[0]);
}

TEST(BytecodeDecoder, records_conditional_edges_and_loop_backedges)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"for x in range(5):\n"
                                                   L"    pass\n");

    BytecodeDecoder decoder(*code_object);
    bool found_conditional = false;
    bool found_backedge = false;
    for(const BytecodeBlock &block: decoder.blocks())
    {
        found_conditional |= block.successors().size() == 2;
        for(BytecodeBlockId successor: block.successors())
        {
            found_backedge |= successor <= block.id();
            const std::vector<BytecodeBlockId> &predecessors =
                decoder.blocks()[successor].predecessors();
            EXPECT_NE(predecessors.end(),
                      std::find(predecessors.begin(), predecessors.end(),
                                block.id()));
        }
    }

    EXPECT_TRUE(found_conditional);
    EXPECT_TRUE(found_backedge);
}

TEST(BytecodeDecoder, preserves_conditional_edge_occurrences_to_same_block)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation_scope(context.thread());
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"<same-target-edge>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    JumpTarget target(&builder);

    builder.emit_lda_true(0).value();
    builder.emit_jump_if_true(0, target).value();
    target.resolve().value();
    builder.emit_lda_none(0).value();
    builder.emit_return(0).value();

    BytecodeDecoder decoder(*builder.finalize().value());
    ASSERT_EQ(2, decoder.blocks().size());

    const BytecodeBlock &source = decoder.blocks()[0];
    const BytecodeBlock &destination = decoder.blocks()[1];
    ASSERT_EQ(2, source.successors().size());
    EXPECT_EQ(destination.id(), source.successors()[0]);
    EXPECT_EQ(destination.id(), source.successors()[1]);
    ASSERT_EQ(2, destination.predecessors().size());
    EXPECT_EQ(source.id(), destination.predecessors()[0]);
    EXPECT_EQ(source.id(), destination.predecessors()[1]);
}

TEST(BytecodeDecoder, block_iteration_yields_compound_operator_once)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"1 << 4\n");

    BytecodeDecoder decoder(*code_object);
    uint32_t instruction_count = 0;
    uint32_t operator_count = 0;
    for(const BytecodeBlock &block: decoder.blocks())
    {
        uint32_t final_next_pc_offset = block.start_pc_offset();
        for(BytecodeInstruction instruction: block.instructions())
        {
            ++instruction_count;
            final_next_pc_offset = instruction.next_pc_offset();
            if(instruction.encoded_opcode() == Bytecode::LShiftSmi)
            {
                ++operator_count;
                ASSERT_TRUE(instruction.continuation_pc_offset().has_value());
                EXPECT_NE(nullptr, instruction.operator_cache());
                EXPECT_EQ(nullptr, instruction.function_call_cache());
            }
            EXPECT_NE(Bytecode::CheckOperatorNotImplemented,
                      instruction.encoded_opcode());
        }
        EXPECT_EQ(block.end_pc_offset(), final_next_pc_offset);
    }

    EXPECT_GT(instruction_count, 0);
    EXPECT_EQ(1, operator_count);
}

TEST(BytecodeDecoder, typed_accessors_select_the_cache_operand)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"obj.value = f(1)\n"
                                            L"result = obj.method(scale=2)\n"
                                            L"g(*args)\n"
                                            L"result + 1\n");
    BytecodeDecoder decoder(*code);
    auto find = [&](Bytecode opcode) -> BytecodeInstruction {
        for(const auto &block: decoder.blocks())
        {
            for(const auto &instruction: block.instructions())
            {
                if(instruction.encoded_opcode() == opcode)
                    return instruction;
            }
        }
        ADD_FAILURE() << "instruction not found: " << bytecode_name(opcode);
        return {};
    };

    EXPECT_NE(nullptr, find(Bytecode::LdaGlobal).module_global_read_cache());
    EXPECT_NE(nullptr,
              find(Bytecode::StaGlobal).module_global_mutation_cache());
    EXPECT_NE(nullptr, find(Bytecode::StoreAttr).attribute_mutation_cache());
    EXPECT_NE(nullptr, find(Bytecode::CallPositional).function_call_cache());
    EXPECT_NE(nullptr, find(Bytecode::CallExpanded).expanded_call_cache());
    EXPECT_NE(nullptr, find(Bytecode::AddSmi).operator_cache());
    EXPECT_EQ(nullptr, find(Bytecode::Return).operator_cache());

    // LoadMethod's cache precedes the continuation register. The call has
    // its own cache, even when both tables use the same numeric index.
    const auto load = find(Bytecode::LoadMethod);
    const auto call = find(Bytecode::CallMethodKeyword);
    EXPECT_NE(nullptr, load.attribute_read_cache());
    EXPECT_EQ(nullptr, load.keyword_call_cache());
    EXPECT_NE(nullptr, call.keyword_call_cache());
    EXPECT_EQ(nullptr, call.attribute_read_cache());
}

TEST(BytecodeDecoder, block_instructions_use_stable_cache_snapshots)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"f(1)\ng(2)\n");
    ASSERT_EQ(2, code_object->inline_caches.function_call_caches.size());
    FunctionCallInlineCache &live_cache =
        code_object->inline_caches.function_call_caches[1];
    live_cache.n_args = 12;

    BytecodeInstruction standalone =
        find_instruction(*code_object, Bytecode::CallPositional);
    EXPECT_EQ(nullptr, standalone.function_call_cache());

    BytecodeDecoder decoder(*code_object);
    live_cache.n_args = 37;

    const FunctionCallInlineCache *snapshot = nullptr;
    for(const BytecodeBlock &block: decoder.blocks())
    {
        for(BytecodeInstruction instruction: block.instructions())
        {
            if(instruction.encoded_opcode() == Bytecode::CallPositional &&
               instruction.operands().back().value == 1)
            {
                snapshot = instruction.function_call_cache();
            }
        }
    }

    ASSERT_NE(nullptr, snapshot);
    EXPECT_NE(&live_cache, snapshot);
    EXPECT_EQ(12, snapshot->n_args);
}

TEST(BytecodeInstruction, truthiness_bundles_cache_and_return_target)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"1 in []\n");
    BytecodeInstruction instruction = find_instruction(*code, Bytecode::ToBool);
    EXPECT_EQ(BytecodeCompoundRole::Truthiness,
              bytecode_info(Bytecode::ToBool).compound_role);
    EXPECT_EQ(3u, bytecode_length(Bytecode::ToBool));
    ASSERT_EQ(1u, instruction.operands().size());
    EXPECT_EQ(BytecodeOperandKind::OperatorCache,
              instruction.operands()[0].kind);
    ASSERT_TRUE(instruction.continuation_pc_offset().has_value());
    EXPECT_EQ(instruction.pc_offset() + 2,
              *instruction.continuation_pc_offset());
    EXPECT_EQ(instruction.pc_offset() + 3, instruction.next_pc_offset());
    BytecodeInstruction continuation =
        decode_instruction(*code, *instruction.continuation_pc_offset());
    EXPECT_EQ(Bytecode::FinishTruthiness, continuation.encoded_opcode());
    EXPECT_EQ(BytecodeCompoundRole::TruthinessContinuation,
              bytecode_info(Bytecode::FinishTruthiness).compound_role);
    EXPECT_EQ(instruction.next_pc_offset(), continuation.next_pc_offset());
    ASSERT_EQ(1u, continuation.sources().size());
    ASSERT_EQ(1u, continuation.destinations().size());
}

TEST(BytecodeInstruction, negative_truthiness_bundles_cache_and_return_target)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"1 not in []\n");
    BytecodeInstruction instruction =
        find_instruction(*code, Bytecode::ToBoolNot);
    EXPECT_EQ(BytecodeCompoundRole::Truthiness,
              bytecode_info(Bytecode::ToBoolNot).compound_role);
    EXPECT_EQ(3u, bytecode_length(Bytecode::ToBoolNot));
    ASSERT_EQ(1u, instruction.operands().size());
    EXPECT_EQ(BytecodeOperandKind::OperatorCache,
              instruction.operands()[0].kind);
    ASSERT_TRUE(instruction.continuation_pc_offset().has_value());
    EXPECT_EQ(instruction.pc_offset() + 2,
              *instruction.continuation_pc_offset());
    EXPECT_EQ(instruction.pc_offset() + 3, instruction.next_pc_offset());
    BytecodeInstruction continuation =
        decode_instruction(*code, *instruction.continuation_pc_offset());
    EXPECT_EQ(Bytecode::FinishTruthinessNot, continuation.encoded_opcode());
    EXPECT_EQ(BytecodeCompoundRole::TruthinessContinuation,
              bytecode_info(Bytecode::FinishTruthinessNot).compound_role);
    EXPECT_EQ(instruction.next_pc_offset(), continuation.next_pc_offset());
    ASSERT_EQ(1u, continuation.sources().size());
    ASSERT_EQ(1u, continuation.destinations().size());
}

TEST(BytecodeInstruction, conditional_truthiness_bundles_share_branch_base)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(
        L"x = 0\nwhile x < 2:\n    x += 1\n    if x or False: pass\nx\n");
    size_t forward = 0, backward = 0;
    BytecodeDecoder decoder(*code);
    for(const BytecodeBlock &block: decoder.blocks())
    {
        for(const BytecodeInstruction &instruction: block.instructions())
        {
            Bytecode opcode = instruction.encoded_opcode();
            if(bytecode_info(opcode).compound_role !=
               BytecodeCompoundRole::ConditionalTruthiness)
                continue;
            auto format = bytecode_info(opcode).format_info();
            EXPECT_EQ(5u, format.length());
            EXPECT_EQ(2u, format.continuation_offset);
            EXPECT_EQ(1u, format.operand_offset(0));
            EXPECT_EQ(3, format.relative_jump_operand_offset());
            ASSERT_EQ(2u, instruction.operands().size());
            EXPECT_EQ(BytecodeOperandKind::OperatorCache,
                      instruction.operands()[0].kind);
            ASSERT_TRUE(instruction.continuation_pc_offset().has_value());
            EXPECT_EQ(instruction.pc_offset() + 2,
                      *instruction.continuation_pc_offset());
            BytecodeInstruction finish = decode_instruction(
                *code, *instruction.continuation_pc_offset());
            EXPECT_EQ((opcode == Bytecode::JumpIfTrue ||
                       opcode == Bytecode::LoopJumpIfTrue)
                          ? Bytecode::FinishJumpIfTrue
                          : Bytecode::FinishJumpIfFalse,
                      finish.encoded_opcode());
            EXPECT_EQ(instruction.next_pc_offset(), finish.next_pc_offset());
            EXPECT_EQ(instruction.jump_target_pc_offset(),
                      finish.jump_target_pc_offset());
            EXPECT_TRUE(instruction.destinations().empty());
            if(*instruction.jump_target_pc_offset() < instruction.pc_offset())
            {
                EXPECT_EQ(Bytecode::LoopJumpIfTrue, opcode);
                ++backward;
            }
            else
            {
                EXPECT_TRUE(opcode == Bytecode::JumpIfTrue ||
                            opcode == Bytecode::JumpIfFalse);
                ++forward;
            }
            for(const BytecodeBlock &candidate: decoder.blocks())
                EXPECT_NE(*instruction.continuation_pc_offset(),
                          candidate.start_pc_offset());
        }
    }
    EXPECT_GT(forward, 0u);
    EXPECT_GT(backward, 0u);
}

TEST(BytecodeInstruction,
     list_builder_register_effects_and_accumulator_preservation)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto name = context.vm().get_or_create_interned_string_value(
        L"<list-builder-effects>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    {
        CodeObjectBuilder::TemporaryReg list_reg(builder);
        builder.emit_create_list(0, list_reg, 0).value();
        builder.emit_star(0, list_reg).value();
        builder.emit_lda_smi(0, 42).value();
        builder.emit_list_append(0, list_reg).value();
        builder.emit_list_to_tuple(0, list_reg).value();
        builder.emit_return(0).value();
    }
    CodeObject *code = builder.finalize().value();

    auto append = find_instruction(*code, Bytecode::ListAppend);
    ASSERT_EQ(2u, append.sources().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot, append.sources()[0].kind);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator, append.sources()[1].kind);
    EXPECT_TRUE(append.destinations().empty());
    auto convert = find_instruction(*code, Bytecode::ListToTuple);
    ASSERT_EQ(1u, convert.sources().size());
    ASSERT_EQ(1u, convert.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
              convert.destinations()[0].kind);
    EXPECT_EQ(convert.sources()[0].frame_offset,
              convert.destinations()[0].frame_offset);
    EXPECT_EQ(append.sources()[0].frame_offset,
              convert.sources()[0].frame_offset);
    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeInstruction,
     exact_container_conversion_reads_register_and_writes_accumulator)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(Bytecode opcode: {Bytecode::ToExactTuple, Bytecode::ToExactList})
    {
        for(bool exact: {false, true})
        {
            for(bool return_source: {false, true})
            {
                SCOPED_TRACE(static_cast<int>(opcode));
                SCOPED_TRACE(exact);
                SCOPED_TRACE(return_source);
                auto name = context.vm().get_or_create_interned_string_value(
                    L"<conversion-effects>");
                CodeObjectBuilder builder(
                    &context.vm(), nullptr,
                    TValue<ModuleObject>::from_oop(
                        context.make_test_module_object(
                            name,
                            context.vm().global_builtins_module().raw_value())),
                    nullptr, name);
                {
                    CodeObjectBuilder::TemporaryReg source(builder);
                    if((opcode == Bytecode::ToExactList) == exact)
                        builder.emit_create_list(0, source, 0).value();
                    else
                        builder.emit_create_tuple(0, source, 0).value();
                    builder.emit_star(0, source).value();
                    builder.emit_lda_smi(0, 42).value();
                    if(opcode == Bytecode::ToExactTuple)
                        builder.emit_to_exact_tuple(0, source).value();
                    else
                        builder.emit_to_exact_list(0, source).value();
                    if(return_source)
                        builder.emit_ldar(0, source).value();
                    builder.emit_return(0).value();
                }
                CodeObject *code = builder.finalize().value();
                auto instruction = find_instruction(*code, opcode);
                ASSERT_EQ(1u, instruction.operands().size());
                ASSERT_EQ(1u, instruction.sources().size());
                EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
                          instruction.sources()[0].kind);
                ASSERT_EQ(1u, instruction.destinations().size());
                EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
                          instruction.destinations()[0].kind);
                EXPECT_FALSE(instruction.continuation_pc_offset().has_value());
                StackRoot<Value> result(
                    context.thread(),
                    context.thread()->run_clovervm_code_object(code));
                ASSERT_FALSE(result.value().is_exception_marker());
                bool expect_tuple = opcode == Bytecode::ToExactTuple;
                if(return_source && !exact)
                    expect_tuple = !expect_tuple;
                if(expect_tuple)
                    EXPECT_TRUE(has_native_layout<Tuple>(result.value()));
                else
                    EXPECT_TRUE(has_native_layout<List>(result.value()));
            }
        }
    }
}

TEST(BytecodeInstruction,
     list_extend_reads_builder_and_accumulator_and_returns_none)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto name =
        context.vm().get_or_create_interned_string_value(L"<extend-effects>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    {
        CodeObjectBuilder::TemporaryReg destination(builder);
        builder.emit_create_list(0, destination, 0).value();
        builder.emit_star(0, destination).value();
        builder.emit_create_tuple(0, destination, 0).value();
        builder.emit_list_extend(0, destination).value();
        builder.emit_return(0).value();
    }
    CodeObject *code = builder.finalize().value();
    auto instruction = find_instruction(*code, Bytecode::ListExtend);
    ASSERT_EQ(1u, instruction.operands().size());
    ASSERT_EQ(2u, instruction.sources().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
              instruction.sources()[0].kind);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              instruction.sources()[1].kind);
    ASSERT_EQ(1u, instruction.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              instruction.destinations()[0].kind);
    EXPECT_FALSE(instruction.continuation_pc_offset().has_value());
    EXPECT_EQ(Value::None(), context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeInstruction, call_keyword_builders_and_traversal_effects)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    auto name =
        context.vm().get_or_create_interned_string_value(L"<keyword-effects>");
    StackRoot<TValue<Dict>> source(
        context.thread(),
        context.thread()->make_object_value<Dict>(context.thread()));
    auto key = context.thread()->make_object_value<String>(L"source");
    source.extract()->string_keyed_insert(context.thread(), key,
                                          Value::from_smi(7));
    StackRoot<TValue<Dict>> empty(
        context.thread(),
        context.thread()->make_object_value<Dict>(context.thread()));
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    uint8_t source_idx = builder.allocate_constant(source.raw_value()).value();
    uint8_t empty_idx = builder.allocate_constant(empty.raw_value()).value();
    uint8_t new_key =
        builder
            .allocate_constant(
                context.vm().get_or_create_interned_string_value(L"added"))
            .value();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 7);
        builder.emit_lda_none(0).value();
        builder.emit_star(0, regs).value();
        builder.emit_lda_constant(0, source_idx).value();
        builder.emit_build_call_keywords(0, regs, regs + 1).value();
        builder.emit_lda_smi(0, 0).value();
        builder.emit_star(0, regs + 2).value();
        builder.emit_dict_next_entry(0, regs + 1, regs + 2, regs + 3).value();
        builder
            .emit_dict_try_string_keyed_insert_if_absent(0, regs + 1, regs + 3,
                                                         regs + 4, regs + 6)
            .value();
        builder.emit_lda_constant(0, empty_idx).value();
        builder.emit_merge_call_keywords(0, regs, regs + 1).value();
        builder.emit_add_call_keyword(0, regs, regs + 1, new_key, regs + 4)
            .value();
        builder.emit_return(0).value();
    }
    CodeObject *code = builder.finalize().value();
    auto build = find_instruction(*code, Bytecode::BuildCallKeywords);
    ASSERT_EQ(2u, build.sources().size());
    ASSERT_EQ(2u, build.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::StackSlot,
              build.destinations()[0].kind);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              build.destinations()[1].kind);
    auto merge = find_instruction(*code, Bytecode::MergeCallKeywords);
    ASSERT_EQ(3u, merge.sources().size());
    ASSERT_EQ(1u, merge.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              merge.destinations()[0].kind);
    auto add = find_instruction(*code, Bytecode::AddCallKeyword);
    ASSERT_EQ(4u, add.operands().size());
    EXPECT_EQ(BytecodeOperandKind::Constant, add.operands()[2].kind);
    ASSERT_EQ(3u, add.sources().size());
    ASSERT_EQ(1u, add.destinations().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              add.destinations()[0].kind);
    auto next = find_instruction(*code, Bytecode::DictNextEntry);
    ASSERT_EQ(2u, next.sources().size());
    ASSERT_EQ(5u, next.destinations().size());
    auto insert =
        find_instruction(*code, Bytecode::DictTryStringKeyedInsertIfAbsent);
    ASSERT_EQ(3u, insert.sources().size());
    ASSERT_EQ(2u, insert.destinations().size());
    EXPECT_EQ(Value::None(), context.thread()->run_clovervm_code_object(code));
    EXPECT_EQ(1u, source.extract()->size());
}

TEST(BytecodeBuilder, method_call_reservation_aligns_receiver_slot)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    TValue<String> name = context.vm().get_or_create_interned_string_value(
        L"<method-call-reservation-test>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);

    auto check_reservation = [&] {
        uint32_t first_free;
        {
            CodeObjectBuilder::TemporaryReg probe(builder);
            first_free = probe;
        }
        bool needs_padding = builder.is_call_frame_aligned_register(first_free);
        {
            CodeObjectBuilder::TemporaryReg span(
                builder, 3, RegisterAlignment::MethodCallFrame);
            uint32_t callable = span;
            EXPECT_EQ(first_free + uint32_t(needs_padding), callable);
            EXPECT_FALSE(builder.is_call_frame_aligned_register(callable));
            EXPECT_TRUE(builder.is_call_frame_aligned_register(callable + 1));
            CodeObjectBuilder::TemporaryReg next(builder);
            EXPECT_EQ(callable + 3, uint32_t(next));
        }
        CodeObjectBuilder::TemporaryReg restored(builder);
        EXPECT_EQ(first_free, uint32_t(restored));
    };
    check_reservation();
    {
        CodeObjectBuilder::TemporaryReg prefix(builder);
        check_reservation();
    }
    builder.emit_return(0).value();
    builder.finalize().value();
}

TEST(BytecodeInstruction, enter_patches_even_count_without_moving_body_or_jumps)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"<enter-patch-test>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    EXPECT_EQ(3u, builder.size());
    JumpTarget target(&builder);
    uint32_t jump_pc = builder.emit_jump(0, target).value();
    {
        CodeObjectBuilder::TemporaryReg slots(builder, 3);
        builder.emit_lda_smi(0, 7).value();
    }
    target.resolve().value();
    uint32_t return_pc = builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    BytecodeInstruction enter = decode_instruction(*code, 0);
    EXPECT_EQ(Bytecode::Enter, enter.encoded_opcode());
    EXPECT_EQ(3u, enter.next_pc_offset());
    ASSERT_EQ(1u, enter.operands().size());
    EXPECT_EQ(BytecodeOperandKind::SlotCountU16, enter.operands()[0].kind);
    EXPECT_EQ(4u, enter.operands()[0].value);
    EXPECT_TRUE(enter.sources().empty());
    ASSERT_EQ(3u, enter.destinations().size());
    for(uint32_t i = 0; i < 3; ++i)
        EXPECT_EQ(-int32_t(i) - 1, enter.destinations()[i].frame_offset);
    EXPECT_EQ(3u, jump_pc);
    EXPECT_EQ(return_pc,
              decode_instruction(*code, jump_pc).jump_target_pc_offset());
}
