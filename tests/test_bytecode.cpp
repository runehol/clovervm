#include "builtin_types/dict.h"
#include "builtin_types/list.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "bytecode/bytecode.h"
#include "bytecode/bytecode_decoder.h"
#include "bytecode/bytecode_instruction.h"
#include "bytecode/bytecode_operands.h"
#include "bytecode/code_object.h"
#include "bytecode/code_object_builder.h"
#include "bytecode/code_object_print.h"
#include "memory/root.h"
#include "test_helpers.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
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

    constexpr OperandWidth widths[] = {
        OperandWidth::Default, OperandWidth::Wide16, OperandWidth::Wide32};

    static_assert(
        [] {
            for(size_t i = 0; i < size_t(BytecodeFormat::Invalid); ++i)
            {
                for(OperandWidth width: widths)
                {
                    const auto &layout =
                        bytecode_format_info(BytecodeFormat(i), width);
                    uint8_t header = width == OperandWidth::Default ? 1 : 2;
                    size_t cursor = header;
                    for(size_t idx = 0; idx < layout.operand_count; ++idx)
                    {
                        if(cursor == layout.continuation_offset)
                            cursor += header;
                        if(layout.operand_offset(idx) != cursor)
                            return false;
                        cursor += layout.operand_width(idx);
                    }
                    // A continuation may have no operands.
                    if(cursor == layout.continuation_offset)
                        cursor += header;
                    if(cursor != layout.length())
                        return false;
                }
            }
            return true;
        }(),
        "Operands and entry headers must fill the bundle without gaps");

    static_assert(
        [] {
            for(OperandWidth width: widths)
            {
                // binary_operator_pc_for_retry subtracts this length from
                // the continuation PC before it knows the head opcode.
                uint8_t head_length =
                    bytecode_format_info(
                        BytecodeFormat::RegisterOperatorCacheWithContinuation,
                        width)
                        .entry_length();
                for(const BytecodeInfo &info: BytecodeInfoTable)
                {
                    if(info.compound_role ==
                           BytecodeCompoundRole::BinaryOperator &&
                       info.format_info(width).continuation_offset !=
                           head_length)
                        return false;
                }
            }
            return true;
        }(),
        "Binary operator retry needs a single head length per width");

    constexpr bool matches_continuation(Bytecode head, Bytecode tail)
    {
        for(OperandWidth width: widths)
        {
            const auto &bundle = bytecode_info(head).format_info(width);
            const auto &entry = bytecode_info(tail).format_info(width);
            if(!bundle.continuation_offset ||
               bundle.entry_length() + entry.length() != bundle.length() ||
               bundle.operand_count < entry.operand_count)
                return false;
            size_t first = bundle.operand_count - entry.operand_count;
            for(size_t i = 0; i < entry.operand_count; ++i)
            {
                const auto &field = bundle.operand(first + i);
                if(field.kind != entry.operand(i).kind ||
                   field.size != entry.operand_width(i) ||
                   field.offset !=
                       bundle.entry_length() + entry.operand_offset(i))
                    return false;
            }
        }
        return true;
    }

    static_assert(matches_continuation(Bytecode::LoadMethod,
                                       Bytecode::FinishLoadMethod));
    static_assert(matches_continuation(Bytecode::JumpIfTrue,
                                       Bytecode::FinishJumpIfTrue));
    static_assert(matches_continuation(Bytecode::JumpIfFalse,
                                       Bytecode::FinishJumpIfFalse));
    static_assert(matches_continuation(Bytecode::ToBool,
                                       Bytecode::FinishTruthiness));
    static_assert(matches_continuation(Bytecode::ToBoolNot,
                                       Bytecode::FinishTruthinessNot));
    static_assert(matches_continuation(Bytecode::BinaryPow,
                                       Bytecode::CheckOperatorNotImplemented));
    static_assert(matches_continuation(Bytecode::BinaryPowSmi,
                                       Bytecode::CheckOperatorNotImplemented));
    static_assert(matches_continuation(
        Bytecode::TernaryPow, Bytecode::CheckTernaryOperatorNotImplemented));
}  // namespace

TEST(BytecodeFormat, scalable_fields_and_fixed_displacements)
{
    constexpr const auto &mov =
        bytecode_info(Bytecode::MovSmi).format_info(OperandWidth::Wide32);
    static_assert(mov.operand(0).is_signed() && mov.operand(1).is_signed());
    static_assert(mov.operand_offset(1) == 6 && mov.length() == 10);

    for(OperandWidth width: widths)
    {
        const auto &jump =
            bytecode_info(Bytecode::JumpIfEqualSmi).format_info(width);
        EXPECT_EQ(2, jump.operand_width(1));
        EXPECT_TRUE(jump.operand(1).is_signed());
        EXPECT_EQ(jump.length() - 2, jump.relative_jump_operand_offset());
        const auto &slots =
            bytecode_format_info(BytecodeFormat::SlotCountU16, width);
        EXPECT_EQ(2, slots.operand_width(0));
        EXPECT_FALSE(slots.operand(0).is_signed());
        const auto &intrinsic =
            bytecode_info(Bytecode::CallRuntimeIntrinsic0).format_info(width);
        EXPECT_EQ(1, intrinsic.operand_width(0));
        EXPECT_FALSE(intrinsic.operand(0).is_signed());
    }
}

TEST(BytecodeFormat, compound_layouts_include_both_entry_headers)
{
    struct Example
    {
        OperandWidth width;
        int binary_head;
        int pair_offset;
        int method_length;
        int jump_head;
        int jump_length;
    };
    constexpr Example examples[] = {
        {OperandWidth::Default, 3, 5, 6, 2, 5},
        {OperandWidth::Wide16, 6, 10, 12, 4, 8},
        {OperandWidth::Wide32, 10, 16, 20, 6, 10},
    };
    for(const auto &ex: examples)
    {
        const auto &binary =
            bytecode_info(Bytecode::BinaryPow).format_info(ex.width);
        const auto &smi =
            bytecode_info(Bytecode::BinaryPowSmi).format_info(ex.width);
        EXPECT_EQ(ex.binary_head, binary.continuation_offset);

        EXPECT_TRUE(smi.operand(0).is_signed());
        EXPECT_FALSE(smi.operand(1).is_signed());

        const auto &method =
            bytecode_info(Bytecode::LoadMethod).format_info(ex.width);
        EXPECT_EQ(ex.pair_offset, method.operand_offset(3));
        EXPECT_EQ(ex.method_length, method.length());

        const auto &jump =
            bytecode_info(Bytecode::JumpIfTrue).format_info(ex.width);
        EXPECT_EQ(ex.jump_head, jump.entry_length());
        EXPECT_EQ(ex.jump_length - 2, jump.relative_jump_operand_offset());
        EXPECT_EQ(ex.jump_length, jump.length());
    }
}

namespace
{
    template <OperandWidth Width>
    void check_binary_operands(int32_t minimum, int32_t maximum,
                               uint32_t max_cache)
    {
        constexpr const auto &layout =
            bytecode_info(Bytecode::BinaryPowSmi).format_info(Width);
        // Both wide operands start at odd addresses.
        alignas(4) uint8_t storage[layout.length() + 1]{};
        uint8_t *pc = storage + 1;
        static_assert(
            std::is_same_v<decltype(read_operand<layout, 0>(pc)), int32_t>);
        static_assert(
            std::is_same_v<decltype(read_operand<layout, 1>(pc)), uint32_t>);

        EXPECT_FALSE(layout.operand(0).fits(int64_t(minimum) - 1));
        EXPECT_FALSE(layout.operand(0).fits(int64_t(maximum) + 1));
        EXPECT_FALSE(layout.operand(1).fits(-1));
        EXPECT_FALSE(layout.operand(1).fits(int64_t(max_cache) + 1));
        for(int32_t value: {minimum, -1, 0, maximum})
        {
            write_operand(pc, layout.operand(0), value);
            EXPECT_EQ(value, read_operand(pc, layout.operand(0)));
            EXPECT_EQ(value, (read_operand<layout, 0>(pc)));
        }
        for(uint32_t value: {0u, max_cache})
        {
            write_operand(pc, layout.operand(1), value);
            EXPECT_EQ(value, read_operand(pc, layout.operand(1)));
            EXPECT_EQ(value, (read_operand<layout, 1>(pc)));
        }
    }
}  // namespace

TEST(BytecodeHeader, resolves_compact_and_prefixed_entries)
{
    const uint8_t compact[] = {uint8_t(Bytecode::Return)};
    BytecodeHeader ret = read_bytecode_header(compact);
    EXPECT_EQ(Bytecode::Return, ret.opcode);
    EXPECT_EQ(OperandWidth::Default, ret.width);
    EXPECT_EQ(1, ret.layout().length());

    const uint8_t bytes[] = {uint8_t(Bytecode::Wide16),
                             uint8_t(Bytecode::MovSmi),
                             0,
                             0,
                             0,
                             0,
                             uint8_t(Bytecode::Wide32),
                             uint8_t(Bytecode::MovSmi),
                             0,
                             0,
                             0,
                             0,
                             0,
                             0,
                             0,
                             0};
    BytecodeHeader first = read_bytecode_header(bytes);
    EXPECT_EQ(Bytecode::MovSmi, first.opcode);
    EXPECT_EQ(OperandWidth::Wide16, first.width);
    ASSERT_EQ(6, first.layout().length());
    BytecodeHeader second =
        read_bytecode_header(bytes + first.layout().length());
    EXPECT_EQ(Bytecode::MovSmi, second.opcode);
    EXPECT_EQ(OperandWidth::Wide32, second.width);
    EXPECT_EQ(10, second.layout().length());
    EXPECT_EQ(&first.info(), &second.info());
}

TEST(BytecodeHeader, prefixes_have_dispatch_slots_only)
{
    static_assert(uint8_t(Bytecode::Wide16) == 255);
    static_assert(uint8_t(Bytecode::Wide32) == 254);
    static_assert(BytecodeTableSize == 256);
    for(Bytecode prefix: {Bytecode::Wide16, Bytecode::Wide32})
    {
        EXPECT_FALSE(is_valid_bytecode(prefix));
        EXPECT_GE(size_t(prefix), BytecodeInfoTable.size());
        EXPECT_LT(size_t(prefix), BytecodeTableSize);
    }
}

TEST(BytecodeHeader, supported_widths_follow_the_bundle_operands)
{
    for(size_t i = 0; i < BytecodeTableSize; ++i)
    {
        Bytecode opcode = Bytecode(i);
        EXPECT_EQ(is_valid_bytecode(opcode),
                  supports_operand_width(opcode, OperandWidth::Default));
    }

    for(OperandWidth width: {OperandWidth::Wide16, OperandWidth::Wide32})
    {
        for(Bytecode opcode:
            {Bytecode::Invalid, Bytecode::Wide16, Bytecode::Wide32,
             Bytecode::Nop, Bytecode::Ldar0, Bytecode::Star15, Bytecode::Enter,
             Bytecode::Jump, Bytecode::LoopJump,
             Bytecode::CallRuntimeIntrinsic0})
        {
            EXPECT_FALSE(supports_operand_width(opcode, width))
                << bytecode_name(opcode);
        }

        for(Bytecode opcode:
            {Bytecode::CallIntrinsic0, Bytecode::CallIntrinsic7,
             Bytecode::MovSmi, Bytecode::JumpIfEqualSmi, Bytecode::BinaryPow,
             Bytecode::CheckOperatorNotImplemented, Bytecode::TernaryPow,
             Bytecode::CheckTernaryOperatorNotImplemented, Bytecode::ToBool,
             Bytecode::FinishTruthiness, Bytecode::FinishTruthinessNot,
             Bytecode::JumpIfTrue, Bytecode::FinishJumpIfTrue,
             Bytecode::FinishJumpIfFalse, Bytecode::LoadMethod,
             Bytecode::FinishLoadMethod})
        {
            EXPECT_TRUE(supports_operand_width(opcode, width))
                << bytecode_name(opcode);
        }
    }
}

#ifndef NDEBUG
TEST(BytecodeHeaderDeathTest, rejects_invalid_and_nested_prefixes)
{
    const uint8_t invalid[] = {uint8_t(Bytecode::Invalid)};
    if constexpr(BytecodeInfoTableSize < size_t(Bytecode::Wide32))
    {
        const uint8_t unused[] = {uint8_t(BytecodeInfoTableSize)};
        EXPECT_DEATH((void)read_bytecode_header(unused),
                     "supports_operand_width");
    }
    const uint8_t bad_opcode[] = {uint8_t(Bytecode::Wide16),
                                  uint8_t(Bytecode::Invalid)};
    const uint8_t nested[] = {uint8_t(Bytecode::Wide32),
                              uint8_t(Bytecode::Wide16)};
    EXPECT_DEATH((void)read_bytecode_header(invalid), "supports_operand_width");
    EXPECT_DEATH((void)read_bytecode_header(bad_opcode),
                 "supports_operand_width");
    EXPECT_DEATH((void)read_bytecode_header(nested), "supports_operand_width");
}

TEST(BytecodeHeaderDeathTest, rejects_prefix_on_fixed_width_entries)
{
    const uint8_t nop[] = {uint8_t(Bytecode::Wide16), uint8_t(Bytecode::Nop)};
    const uint8_t enter[] = {uint8_t(Bytecode::Wide32),
                             uint8_t(Bytecode::Enter), 0, 0};
    EXPECT_DEATH((void)read_bytecode_header(nop), "supports_operand_width");
    EXPECT_DEATH((void)read_bytecode_header(enter), "supports_operand_width");
}
#endif

TEST(BytecodeOperands, signed_and_unsigned_boundaries)
{
    check_binary_operands<OperandWidth::Default>(INT8_MIN, INT8_MAX, UINT8_MAX);
    check_binary_operands<OperandWidth::Wide16>(INT16_MIN, INT16_MAX,
                                                UINT16_MAX);
    check_binary_operands<OperandWidth::Wide32>(INT32_MIN, INT32_MAX,
                                                UINT32_MAX);
}

TEST(BytecodeOperands, method_pair_is_addressable_from_both_entries)
{
    constexpr auto width = OperandWidth::Wide32;
    constexpr const auto &method =
        bytecode_info(Bytecode::LoadMethod).format_info(width);
    constexpr const auto &finish =
        bytecode_info(Bytecode::FinishLoadMethod).format_info(width);
    constexpr uint8_t prefix = uint8_t(Bytecode::Wide32);
    std::array<uint8_t, 20> bytes = {
        prefix, uint8_t(Bytecode::LoadMethod),
        0,      0,
        0,      0,
        0,      0,
        0,      0,
        0,      0,
        0,      0,
        prefix, uint8_t(Bytecode::FinishLoadMethod),
        0,      0,
        0,      0};
    uint8_t *pc = bytes.data();
    uint8_t *tail = pc + method.continuation_offset;
    BytecodeHeader head = read_bytecode_header(pc);
    BytecodeHeader continuation = read_bytecode_header(tail);
    EXPECT_EQ(Bytecode::LoadMethod, head.opcode);
    EXPECT_EQ(width, head.width);
    EXPECT_EQ(Bytecode::FinishLoadMethod, continuation.opcode);
    EXPECT_EQ(width, continuation.width);
    EXPECT_EQ(head.layout().length(),
              head.layout().entry_length() + continuation.layout().length());
    EXPECT_EQ(Bytecode::LoadMethod, read_opcode<width>(pc));
    EXPECT_EQ(Bytecode::FinishLoadMethod, read_opcode<width>(tail));
    write_operand(pc, method.operand(1), 0xfedcba98u);
    write_operand(tail, finish.operand(0), -180);
    const std::array<uint8_t, 20> expected = {
        prefix, uint8_t(Bytecode::LoadMethod),
        0,      0,
        0,      0,
        0x98,   0xba,
        0xdc,   0xfe,
        0,      0,
        0,      0,
        prefix, uint8_t(Bytecode::FinishLoadMethod),
        0x4c,   0xff,
        0xff,   0xff};
    EXPECT_EQ(expected, bytes);
    EXPECT_EQ(0xfedcba98u, (read_operand<method, 1>(pc)));
    EXPECT_EQ(-180, (read_operand<method, 3>(pc)));
    EXPECT_EQ(-180, (read_operand<finish, 0>(tail)));
}

TEST(BytecodeOperands, branch_displacement_stays_signed_and_two_bytes)
{
    constexpr const auto &jump =
        bytecode_info(Bytecode::JumpIfTrue).format_info(OperandWidth::Wide32);
    uint8_t bytes[] = {uint8_t(Bytecode::Wide32),
                       uint8_t(Bytecode::JumpIfTrue),
                       0,
                       0,
                       0,
                       0,
                       uint8_t(Bytecode::Wide32),
                       uint8_t(Bytecode::FinishJumpIfTrue),
                       0x34,
                       0x80,
                       uint8_t(Bytecode::Return)};
    EXPECT_EQ(-32716, (read_operand<jump, 1>(bytes)));
    write_operand(bytes, jump.operand(1), -2);
    EXPECT_EQ(0xfe, bytes[8]);
    EXPECT_EQ(0xff, bytes[9]);
    EXPECT_EQ(Bytecode::Return,
              read_opcode<OperandWidth::Default>(bytes + jump.length()));
}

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

TEST(BytecodeBuilder, lda_smi_uses_smallest_signed_width_and_tracks_source)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<smi>"));
    struct Case
    {
        int32_t value;
        OperandWidth width;
        uint32_t length;
    };
    constexpr Case cases[] = {
        {INT32_MIN, OperandWidth::Wide32, 6},
        {-32769, OperandWidth::Wide32, 6},
        {-32768, OperandWidth::Wide16, 4},
        {-129, OperandWidth::Wide16, 4},
        {-128, OperandWidth::Default, 2},
        {127, OperandWidth::Default, 2},
        {128, OperandWidth::Wide16, 4},
        {32767, OperandWidth::Wide16, 4},
        {32768, OperandWidth::Wide32, 6},
        {INT32_MAX, OperandWidth::Wide32, 6},
    };
    uint32_t start = builder.size();
    uint32_t pc = start;
    uint32_t source = 1;
    for(const auto &ex: cases)
    {
        EXPECT_EQ(pc, builder.emit_lda_smi(source++, ex.value).value());
        pc += ex.length;
    }
    EXPECT_EQ(pc, builder.emit_return(source).value());
    CodeObject *code = builder.finalize().value();
    ASSERT_EQ(code->code.size(), code->source_offsets.size());
    source = 1;
    pc = start;
    for(const auto &ex: cases)
    {
        BytecodeInstruction instruction = decode_instruction(*code, pc);
        EXPECT_EQ(Bytecode::LdaSmi, instruction.encoded_opcode());
        EXPECT_EQ(ex.width, instruction.width());
        ASSERT_EQ(1u, instruction.operands().size());
        EXPECT_EQ(BytecodeOperandKind::Smi, instruction.operands()[0].kind);
        EXPECT_EQ(ex.value, instruction.operands()[0].value);
        ASSERT_EQ(pc + ex.length, instruction.next_pc_offset());
        for(uint32_t i = 0; i < ex.length; ++i)
            EXPECT_EQ(source, code->source_offsets[pc + i]);
        pc += ex.length;
        ++source;
    }
    EXPECT_EQ(Value::from_smi(INT32_MAX),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, mov_smi_uses_widest_of_frame_offset_and_immediate)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<mov>"));
    struct Case
    {
        RegisterIndex offset;
        int32_t value;
        OperandWidth width;
    };
    constexpr Case cases[] = {
        {-128, 127, OperandWidth::Default},
        {-129, 1, OperandWidth::Wide16},
        {-32768, -128, OperandWidth::Wide16},
        {-32769, 128, OperandWidth::Wide32},
        {-5, -129, OperandWidth::Wide16},
        {-129, 32768, OperandWidth::Wide32},
        {-5, INT32_MIN, OperandWidth::Wide32},
    };
    uint32_t pc = builder.size();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32769);
        for(const auto &ex: cases)
            builder
                .emit_mov_smi(0, regs[local_register(0) - ex.offset], ex.value)
                .value();
        builder.emit_ldar(0, regs[0]).value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(const auto &ex: cases)
    {
        BytecodeInstruction instruction = decode_instruction(*code, pc);
        EXPECT_EQ(Bytecode::MovSmi, instruction.encoded_opcode());
        EXPECT_EQ(ex.width, instruction.width());
        ASSERT_EQ(1u, instruction.destinations().size());
        EXPECT_EQ(ex.offset, instruction.destinations()[0].frame_offset);
        ASSERT_EQ(2u, instruction.operands().size());
        EXPECT_EQ(ex.value, instruction.operands()[1].value);
        pc = instruction.next_pc_offset();
    }
    EXPECT_EQ(Value::from_smi(INT32_MIN),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, unrepresentable_smi_leaves_instruction_stream_unchanged)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<overflow>"));
    size_t start = builder.size();
    for(int64_t value: {int64_t(INT32_MIN) - 1, int64_t(INT32_MAX) + 1})
    {
        EXPECT_TRUE(builder.emit_lda_smi(1, value).has_exception());
        ASSERT_TRUE(thread->has_pending_exception());
        thread->clear_pending_exception();
        EXPECT_EQ(start, builder.size());
    }
    EXPECT_EQ(start, builder.emit_lda_smi(2, 42).value());
    builder.emit_return(2).value();
    CodeObject *code = builder.finalize().value();
    EXPECT_EQ(2u, code->source_offsets[start]);
    EXPECT_EQ(Value::from_smi(42), thread->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, register_transfers_select_compact_and_wide_encodings)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<transfers>"));
    struct Case
    {
        uint32_t index;
        Bytecode store;
        Bytecode load;
        OperandWidth width;
    };
    constexpr Case cases[] = {
        {0, Bytecode::Star0, Bytecode::Ldar0, OperandWidth::Default},
        {15, Bytecode::Star15, Bytecode::Ldar15, OperandWidth::Default},
        {16, Bytecode::Star, Bytecode::Ldar, OperandWidth::Default},
        {123, Bytecode::Star, Bytecode::Ldar, OperandWidth::Default},
        {124, Bytecode::Star, Bytecode::Ldar, OperandWidth::Wide16},
        {32763, Bytecode::Star, Bytecode::Ldar, OperandWidth::Wide16},
        {32764, Bytecode::Star, Bytecode::Ldar, OperandWidth::Wide32},
    };
    builder.emit_lda_smi(0, 42).value();
    uint32_t pc = builder.size();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32769);
        for(const auto &ex: cases)
        {
            builder.emit_star(0, regs[ex.index]).value();
            builder.emit_ldar(0, regs[ex.index]).value();
        }
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(const auto &ex: cases)
    {
        for(Bytecode expected: {ex.store, ex.load})
        {
            BytecodeInstruction op = decode_instruction(*code, pc);
            EXPECT_EQ(expected, op.encoded_opcode());
            EXPECT_EQ(ex.width, op.width());
            ASSERT_EQ(1u, op.operands().size());
            EXPECT_EQ(local_register(ex.index),
                      op.operands()[0].register_index());
            pc = op.next_pc_offset();
        }
    }
    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, last_register_widens_all_six_operands)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<dict insert>"));
    uint32_t pc;
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32769);
        pc = builder
                 .emit_dict_insert_new(0, regs[0], regs[1], regs[2], regs[3],
                                       regs[4], regs[32768])
                 .value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    BytecodeInstruction op = decode_instruction(*code, pc);
    ASSERT_EQ(Bytecode::DictInsertNew, op.encoded_opcode());
    EXPECT_EQ(OperandWidth::Wide32, op.width());
    EXPECT_EQ(pc + 26, op.next_pc_offset());
    ASSERT_EQ(6u, op.sources().size());
    for(int i = 0; i < 5; ++i)
        EXPECT_EQ(local_register(i), op.sources()[i].frame_offset);
    EXPECT_EQ(local_register(32768), op.sources()[5].frame_offset);
}

TEST(BytecodeBuilder, collection_width_and_source_span_follow_base_and_count)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<collections>"));
    struct Case
    {
        uint32_t base;
        uint32_t count;
        OperandWidth width;
    };
    constexpr Case cases[] = {
        {0, 0, OperandWidth::Default},    {0, 255, OperandWidth::Default},
        {0, 256, OperandWidth::Wide16},   {128, 2, OperandWidth::Wide16},
        {32768, 2, OperandWidth::Wide32},
    };
    uint32_t pc = builder.size();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32772);
        for(const auto &ex: cases)
        {
            builder.emit_create_list(0, regs[ex.base], ex.count).value();
            builder.emit_create_tuple(0, regs[ex.base], ex.count).value();
            builder.emit_create_dict(0, regs[ex.base], ex.count).value();
        }
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(const auto &ex: cases)
    {
        for(Bytecode opcode:
            {Bytecode::CreateList, Bytecode::CreateTuple, Bytecode::CreateDict})
        {
            BytecodeInstruction op = decode_instruction(*code, pc);
            ASSERT_EQ(opcode, op.encoded_opcode());
            EXPECT_EQ(ex.width, op.width());
            ASSERT_EQ(2u, op.operands().size());
            EXPECT_EQ(ex.count, op.operands()[1].value);
            uint32_t slots =
                opcode == Bytecode::CreateDict ? 2 * ex.count : ex.count;
            ASSERT_EQ(slots, op.sources().size());
            for(uint32_t i = 0; i < slots; ++i)
                EXPECT_EQ(local_register(ex.base + i),
                          op.sources()[i].frame_offset);
            pc = op.next_pc_offset();
        }
    }
}

TEST(BytecodeBuilder, constant_indices_select_width_and_survive_deduplication)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<constants>"));
    for(uint32_t i = 0; i <= 65536; ++i)
        ASSERT_EQ(i, builder.allocate_constant(Value::from_smi(i)).value());
    uint32_t pc = builder.size();
    struct Site
    {
        uint32_t index;
        OperandWidth width;
    };
    constexpr Site sites[] = {{255, OperandWidth::Default},
                              {256, OperandWidth::Wide16},
                              {65535, OperandWidth::Wide16},
                              {65536, OperandWidth::Wide32}};
    for(const auto &site: sites)
    {
        uint32_t index =
            builder.allocate_constant(Value::from_smi(site.index)).value();
        EXPECT_EQ(site.index, index);
        builder.emit_lda_constant(0, index).value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    EXPECT_EQ(65537u, code->constant_table.size());
    for(const auto &site: sites)
    {
        BytecodeInstruction op = decode_instruction(*code, pc);
        ASSERT_EQ(Bytecode::LdaConstant, op.encoded_opcode());
        EXPECT_EQ(site.width, op.width());
        EXPECT_EQ(site.index, op.operands()[0].value);
        pc = op.next_pc_offset();
    }
}

TEST(BytecodeBuilder, global_and_attribute_cache_indices_select_bundle_width)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<cache sites>"));
    uint32_t name =
        builder
            .allocate_constant(context.vm()
                                   .get_or_create_interned_string_value(L"x")
                                   .raw_value())
            .value();
    struct Site
    {
        uint32_t index;
        OperandWidth width;
        uint32_t pc = 0;
    };
    Site sites[] = {{255, OperandWidth::Default},
                    {256, OperandWidth::Wide16},
                    {65535, OperandWidth::Wide16},
                    {65536, OperandWidth::Wide32}};
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 3);
        uint32_t next = 0;
        for(auto &site: sites)
        {
            while(next < site.index)
            {
                builder.emit_lda_global(0, name).value();
                builder.emit_sta_global(0, name).value();
                builder.emit_load_attr(0, regs[0], name).value();
                builder.emit_store_attr(0, regs[0], name).value();
                ++next;
            }
            site.pc = builder.emit_lda_global_to(0, name, regs[0]).value();
            builder.emit_sta_global(0, name).value();
            builder.emit_load_method(0, regs[0], name, regs[1]).value();
            builder.emit_del_attr(0, regs[0], name).value();
            ++next;
        }
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(const auto &site: sites)
    {
        uint32_t pc = site.pc;
        for(Bytecode opcode: {Bytecode::LdaGlobalTo, Bytecode::StaGlobal,
                              Bytecode::LoadMethod, Bytecode::DelAttr})
        {
            BytecodeInstruction op = decode_instruction(*code, pc);
            ASSERT_EQ(opcode, op.encoded_opcode());
            EXPECT_EQ(site.width, op.width());
            EXPECT_EQ(
                site.index,
                op.operands()[bytecode_info(opcode).cache_operand_index].value);
            if(opcode == Bytecode::LoadMethod)
            {
                ASSERT_TRUE(op.continuation_pc_offset().has_value());
                EXPECT_EQ(site.width, decode_instruction(
                                          *code, *op.continuation_pc_offset())
                                          .width());
            }
            pc = op.next_pc_offset();
        }
    }
}

TEST(BytecodeBuilder, call_cache_indices_select_instruction_width)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<call sites>"));
    uint32_t names =
        builder
            .allocate_constant(
                context.thread()->make_object_value<Tuple>(0).raw_value())
            .value();
    struct Site
    {
        uint32_t index;
        OperandWidth width;
        uint32_t pc = 0;
    };
    Site sites[] = {{255, OperandWidth::Default},
                    {256, OperandWidth::Wide16},
                    {65535, OperandWidth::Wide16},
                    {65536, OperandWidth::Wide32}};
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 3);
        CodeObjectBuilder::TemporaryReg args(builder);
        uint32_t next = 0;
        for(auto &site: sites)
        {
            for(; next <= site.index; ++next)
            {
                site.pc = builder.emit_call_positional(0, regs[0], args[0], 1)
                              .value();
                builder
                    .emit_call_keyword(0, regs[0], args[0], 1, regs[1], 0,
                                       names)
                    .value();
                builder.emit_call_expanded(0, regs[0], regs[1]).value();
            }
        }
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(const auto &site: sites)
    {
        uint32_t pc = site.pc;
        for(Bytecode opcode: {Bytecode::CallPositional, Bytecode::CallKeyword,
                              Bytecode::CallExpanded})
        {
            BytecodeInstruction op = decode_instruction(*code, pc);
            ASSERT_EQ(opcode, op.encoded_opcode());
            EXPECT_EQ(site.width, op.width());
            EXPECT_EQ(
                site.index,
                op.operands()[bytecode_info(opcode).cache_operand_index].value);
            pc = op.next_pc_offset();
        }
    }
}

TEST(BytecodeBuilder, distant_registers_widen_small_global_and_attribute_sites)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(&context.vm(), nullptr,
                              context.vm().global_builtins_module(), nullptr,
                              context.vm().get_or_create_interned_string_value(
                                  L"<distant receiver>"));
    uint32_t name =
        builder
            .allocate_constant(context.vm()
                                   .get_or_create_interned_string_value(L"x")
                                   .raw_value())
            .value();
    uint32_t pc = builder.size();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32769);
        builder.emit_lda_global_to(0, name, regs[124]).value();
        builder.emit_store_attr(0, regs[32764], name).value();
        builder.emit_load_attr(0, regs[124], name).value();
        builder.emit_del_attr(0, regs[32764], name).value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(int offset: {-129, -32769, -129, -32769})
    {
        BytecodeInstruction op = decode_instruction(*code, pc);
        EXPECT_EQ(offset == -129 ? OperandWidth::Wide16 : OperandWidth::Wide32,
                  op.width());
        size_t reg = op.encoded_opcode() == Bytecode::LdaGlobalTo ? 2 : 0;
        EXPECT_EQ(offset, op.operands()[reg].register_index());
        pc = op.next_pc_offset();
    }
}

TEST(BytecodeBuilder, operator_cache_width_scales_the_whole_bundle)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<operator sites>"));
    builder.emit_lda_smi(0, 0).value();
    struct Site
    {
        uint32_t index;
        OperandWidth width;
        uint32_t head;
        uint32_t length;
        uint32_t pc = 0;
    };
    Site sites[] = {{255, OperandWidth::Default, 3, 4},
                    {256, OperandWidth::Wide16, 6, 8},
                    {65535, OperandWidth::Wide16, 6, 8},
                    {65536, OperandWidth::Wide32, 10, 12}};
    uint32_t next = 0;
    for(auto &site: sites)
    {
        while(next < site.index)
        {
            builder.emit_operator_smi(next, Bytecode::AddSmi, 1).value();
            ++next;
        }
        site.pc =
            builder.emit_operator_smi(next++, Bytecode::AddSmi, 1).value();
    }
    builder.emit_return(next).value();
    CodeObject *code = builder.finalize().value();
    ASSERT_EQ(next, code->inline_caches.operator_caches.size());
    EXPECT_GE(code->get_interpreter_below_fp_slots(), FrameBelowFpSlots);
    for(const auto &site: sites)
    {
        BytecodeInstruction op = decode_instruction(*code, site.pc);
        EXPECT_EQ(site.width, op.width());
        ASSERT_EQ(2u, op.operands().size());
        EXPECT_EQ(BytecodeOperandKind::OperatorCache, op.operands()[1].kind);
        EXPECT_EQ(site.index, op.operands()[1].value);
        ASSERT_EQ(site.pc + site.head, op.continuation_pc_offset());
        EXPECT_EQ(site.pc + site.length, op.next_pc_offset());
        BytecodeInstruction tail =
            decode_instruction(*code, site.pc + site.head);
        EXPECT_EQ(Bytecode::CheckOperatorNotImplemented, tail.encoded_opcode());
        EXPECT_EQ(site.width, tail.width());
        EXPECT_EQ(op.next_pc_offset(), tail.next_pc_offset());
        for(uint32_t i = 0; i < site.length; ++i)
            EXPECT_EQ(site.index, code->source_offsets[site.pc + i]);
    }
    EXPECT_EQ(Value::from_smi(65537),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, wide_operator_immediate_preserves_signed_value)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<operator smi>"));
    builder.emit_lda_smi(0, 1).value();
    uint32_t add = builder.emit_operator_smi(0, Bytecode::AddSmi, -129).value();
    uint32_t sub =
        builder.emit_operator_smi(0, Bytecode::SubSmi, 32768).value();
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    EXPECT_EQ(OperandWidth::Wide16, decode_instruction(*code, add).width());
    EXPECT_EQ(OperandWidth::Wide32, decode_instruction(*code, sub).width());
    EXPECT_EQ(Value::from_smi(-32896),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, iterator_branches_scale_only_the_register)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<iterators>"));
    constexpr Bytecode opcodes[] = {
        Bytecode::ForIter,       Bytecode::ForPrepRange1,
        Bytecode::ForPrepRange2, Bytecode::ForPrepRange3,
        Bytecode::ForIterRange1, Bytecode::ForIterRangeStep};
    JumpTarget exit(&builder);
    uint32_t pc = builder.size();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 32772);
        for(uint32_t index: {124u, 32764u})
        {
            RegisterIndex reg = regs[index];
            builder.emit_for_iter(0, reg, exit).value();
            for(Bytecode op: {Bytecode::ForPrepRange1, Bytecode::ForPrepRange2,
                              Bytecode::ForPrepRange3})
                builder.emit_for_prep_range(0, op, reg, exit).value();
            for(Bytecode op:
                {Bytecode::ForIterRange1, Bytecode::ForIterRangeStep})
                builder.emit_for_iter_range(0, op, reg, exit).value();
        }
    }
    uint32_t end = builder.emit_lda_none(0).value();
    exit.resolve().value();
    uint32_t dest = builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(int offset: {-129, -32769})
    {
        for(Bytecode opcode: opcodes)
        {
            BytecodeInstruction jump = decode_instruction(*code, pc);
            EXPECT_EQ(opcode, jump.encoded_opcode());
            EXPECT_EQ(offset == -129 ? OperandWidth::Wide16
                                     : OperandWidth::Wide32,
                      jump.width());
            EXPECT_EQ(pc + (offset == -129 ? 6 : 8), jump.next_pc_offset());
            ASSERT_EQ(2u, jump.operands().size());
            EXPECT_EQ(offset, jump.operands()[0].register_index());
            EXPECT_EQ(dest, jump.jump_target_pc_offset());
            pc = jump.next_pc_offset();
        }
    }
    EXPECT_EQ(end, pc);
}

TEST(BytecodeBuilder, enter_checks_the_aligned_slot_count_before_patching)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    for(uint32_t slots: {65534u, 65535u})
    {
        CodeObjectBuilder builder(
            &context.vm(), nullptr, context.vm().global_builtins_module(),
            nullptr,
            context.vm().get_or_create_interned_string_value(L"<frame>"));
        {
            CodeObjectBuilder::TemporaryReg temps(builder, slots);
        }
        builder.emit_return(0).value();
        Expected<CodeObject *> result = builder.finalize();
        if(slots == 65535)
        {
            // Alignment adds one slot, exceeding Enter's fixed unsigned field.
            ASSERT_TRUE(result.has_exception());
            EXPECT_EQ(thread->class_for_builtin_name(L"SystemError"),
                      thread->class_of_value(
                          thread->pending_exception_object().raw_value()));
            thread->clear_pending_exception();
            continue;
        }
        ASSERT_TRUE(result.has_value());
        BytecodeInstruction enter = decode_instruction(*result.value(), 0);
        EXPECT_EQ(Bytecode::Enter, enter.encoded_opcode());
        EXPECT_EQ(3u, enter.next_pc_offset());
        EXPECT_EQ(slots, enter.operands()[0].value);
    }
}

TEST(BytecodeBuilder, wide_smi_branch_displacement_limits)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    for(int displacement: {-32769, -32768, 32767, 32768})
    {
        SCOPED_TRACE(displacement);
        CodeObjectBuilder builder(
            &context.vm(), nullptr, context.vm().global_builtins_module(),
            nullptr,
            context.vm().get_or_create_interned_string_value(L"<branch>"));
        bool backward = displacement < 0;
        int32_t immediate = backward ? -129 : 32768;
        uint32_t length = backward ? 6 : 8;
        builder.emit_lda_smi(0, immediate).value();
        uint32_t pc;
        uint32_t dest;
        {
            JumpTarget target(&builder);
            if(backward)
            {
                target.resolve().value();
                dest = builder.size();
                for(int i = int(length); i < -displacement; ++i)
                    builder.emit_lda_none(0).value();
                pc = builder.size();
                Expected<uint32_t> branch =
                    builder.emit_jump_if_equal_smi(0, immediate, target);
                EXPECT_EQ(displacement < INT16_MIN, branch.has_exception());
            }
            else
            {
                pc = builder.emit_jump_if_equal_smi(0, immediate, target)
                         .value();
                for(int i = 0; i < displacement; ++i)
                    builder.emit_lda_none(0).value();
                dest = builder.size();
                Expected<void> resolved = target.resolve();
                EXPECT_EQ(displacement > INT16_MAX, resolved.has_exception());
            }
        }
        if(displacement < INT16_MIN || displacement > INT16_MAX)
        {
            ASSERT_TRUE(thread->has_pending_exception());
            EXPECT_EQ(thread->class_for_builtin_name(L"SystemError"),
                      thread->class_of_value(
                          thread->pending_exception_object().raw_value()));
            thread->clear_pending_exception();
            continue;
        }
        builder.emit_return(0).value();
        CodeObject *code = builder.finalize().value();
        BytecodeInstruction jump = decode_instruction(*code, pc);
        EXPECT_EQ(pc + length, jump.next_pc_offset());
        ASSERT_EQ(2u, jump.operands().size());
        EXPECT_EQ(immediate, jump.operands()[0].value);
        EXPECT_EQ(displacement, jump.operands()[1].value);
        EXPECT_EQ(dest, jump.jump_target_pc_offset());
        EXPECT_EQ(backward ? Value::None() : Value::from_smi(immediate),
                  thread->run_clovervm_code_object(code));
    }
}

TEST(BytecodeBuilder, wide_conditional_jumps_relocate_from_the_end_of_the_tail)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<jumps>"));
    builder.emit_lda_smi(0, 1).value();
    for(int i = 0; i < 256; ++i)
        builder.emit_unary_op(0, Bytecode::Pos).value();
    JumpTarget forward(&builder);
    JumpTarget back(&builder);
    uint32_t first = builder.emit_jump_if_true(0, forward).value();
    back.resolve().value();
    uint32_t dest = builder.emit_lda_smi(0, 42).value();
    builder.emit_return(0).value();
    forward.resolve().value();
    uint32_t loop = builder.emit_lda_false(0).value();
    uint32_t second = builder.emit_loop_jump_if_false(0, back).value();
    builder.emit_lda_none(0).value();
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    for(uint32_t pc: {first, second})
    {
        BytecodeInstruction jump = decode_instruction(*code, pc);
        EXPECT_EQ(OperandWidth::Wide16, jump.width());
        EXPECT_EQ(pc + 4, jump.continuation_pc_offset());
        EXPECT_EQ(pc + 8, jump.next_pc_offset());
        EXPECT_EQ(pc == first ? loop : dest, jump.jump_target_pc_offset());
        EXPECT_EQ(jump.jump_target_pc_offset(),
                  decode_instruction(*code, pc + 4).jump_target_pc_offset());
    }
    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeBuilder, wide_special_method_cache_precedes_error_constants)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<special>"));
    builder.emit_lda_smi(0, 1).value();
    for(int i = 0; i < 256; ++i)
        builder.emit_unary_op(0, Bytecode::Pos).value();
    uint32_t name =
        builder
            .allocate_constant(
                context.vm()
                    .get_or_create_interned_string_value(L"__hash__")
                    .raw_value())
            .value();
    uint32_t type =
        builder
            .allocate_constant(Value::from_oop(
                context.thread()->class_for_builtin_name(L"TypeError")))
            .value();
    uint32_t message =
        builder
            .allocate_constant(
                context.vm()
                    .get_or_create_interned_string_value(L"unhashable")
                    .raw_value())
            .value();
    uint32_t pc;
    {
        CodeObjectBuilder::TemporaryReg args(builder);
        builder.emit_mov_smi(0, args[0], 42).value();
        pc =
            builder.emit_call_special_method(0, args[0], name, 0, type, message)
                .value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    BytecodeInstruction call = decode_instruction(*code, pc);
    EXPECT_EQ(OperandWidth::Wide16, call.width());
    ASSERT_EQ(5u, call.operands().size());
    EXPECT_EQ(256, call.operands()[2].value);
    EXPECT_EQ(type, call.operands()[3].value);
    EXPECT_EQ(message, call.operands()[4].value);
    EXPECT_EQ(Value::from_smi(42),
              context.thread()->run_clovervm_code_object(code));
}

TEST(BytecodeInstruction, operator_sources_follow_method_argument_order)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"obj[key] = value\nkey in obj\n");

    BytecodeInstruction store = find_instruction(*code, Bytecode::SetItem);
    ASSERT_EQ(3u, store.sources().size());
    EXPECT_EQ(store.operands()[0].value, store.sources()[0].frame_offset);
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator, store.sources()[1].kind);
    EXPECT_EQ(store.operands()[1].value, store.sources()[2].frame_offset);

    BytecodeInstruction contains = find_instruction(*code, Bytecode::Contains);
    ASSERT_EQ(2u, contains.sources().size());
    EXPECT_EQ(BytecodeValueLocationKind::Accumulator,
              contains.sources()[0].kind);
    EXPECT_EQ(contains.operands()[0].value, contains.sources()[1].frame_offset);
}

TEST(BytecodeInstruction, compact_register_forms_are_normalized)
{
    test::VmTestContext context;
    CodeObject *code_object = context.compile_file(L"[None]\n");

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
    EXPECT_EQ(instruction.operands()[0].value,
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
    EXPECT_EQ(10, prep.operands()[1].value);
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
    EXPECT_LT(backedge.operands()[0].value, 0);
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

TEST(KeywordCallInlineCache, copy_clones_keyword_destination_indices)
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
    live.adaptation_entry =
        keyword_adaptation_entry(FunctionCallAdaptation::Full);
    live.receiver_binding = ReceiverBinding::PrependCallable;
    live.guard = CallTargetGuard::receiver_shape(
        target.value().get_ptr()->get_shape(), cell.get());
    live.n_kw_args = 3;
    live.keyword_destinations = std::make_unique<int32_t[]>(live.n_kw_args);
    live.keyword_destinations[0] = 0;
    live.keyword_destinations[1] = UnmatchedKeyword;
    live.keyword_destinations[2] = 129;

    InlineCacheTables snapshot_tables = live_tables;
    ASSERT_EQ(1, snapshot_tables.keyword_call_caches.size());
    const KeywordCallInlineCache &snapshot =
        snapshot_tables.keyword_call_caches[0];
    EXPECT_EQ(live.adaptation_entry, snapshot.adaptation_entry);
    EXPECT_EQ(live.receiver_binding, snapshot.receiver_binding);
    EXPECT_EQ(live.guard.kind, snapshot.guard.kind);
    EXPECT_EQ(live.guard.identity, snapshot.guard.identity);
    EXPECT_EQ(live.guard.validity_cell, snapshot.guard.validity_cell);
    EXPECT_EQ(live.n_kw_args, snapshot.n_kw_args);
    ASSERT_NE(nullptr, snapshot.keyword_destinations);
    EXPECT_NE(live.keyword_destinations.get(),
              snapshot.keyword_destinations.get());
    EXPECT_EQ(0, snapshot.keyword_destinations[0]);
    EXPECT_EQ(UnmatchedKeyword, snapshot.keyword_destinations[1]);
    EXPECT_EQ(129, snapshot.keyword_destinations[2]);

    live.keyword_destinations[1] = 4;
    EXPECT_EQ(UnmatchedKeyword, snapshot.keyword_destinations[1]);
}

TEST(BytecodeDecoder, mixed_width_blocks_use_prefix_pcs)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"pass\n");
    constexpr uint8_t w16 = uint8_t(Bytecode::Wide16);
    constexpr uint8_t w32 = uint8_t(Bytecode::Wide32);
    code->code = {/*  0 */ uint8_t(Bytecode::Enter),
                  0,
                  0,
                  /*  3 */ w16,
                  uint8_t(Bytecode::JumpIfTrue),
                  0,
                  1,
                  /*  7 */ w16,
                  uint8_t(Bytecode::FinishJumpIfTrue),
                  9,
                  0,
                  /* 11 */ w32,
                  uint8_t(Bytecode::LdaSmi),
                  0,
                  0,
                  0,
                  0x80,
                  /* 17 */ uint8_t(Bytecode::LoopJump),
                  0xef,
                  0xff,
                  /* 20 */ w32,
                  uint8_t(Bytecode::LdaConstant),
                  0xff,
                  0xff,
                  0xff,
                  0xff,
                  /* 26 */ uint8_t(Bytecode::Return),
                  /* 27 */ w16,
                  uint8_t(Bytecode::LdaSmi),
                  0,
                  0x80,
                  /* 31 */ uint8_t(Bytecode::Return)};
    code->source_offsets.resize(code->code.size());
    code->exception_table.push_back({3, 11, 27});
    code->inline_caches.operator_caches.resize(257);
    BytecodeDecoder decoder(*code);
    ASSERT_EQ(5u, decoder.blocks().size());
    const auto &branch = find_block(decoder, 3);
    const auto &body = find_block(decoder, 11);
    const auto &exit = find_block(decoder, 20);
    const auto &handler = find_block(decoder, 27);
    ASSERT_EQ(1u, branch.instructions().size());
    BytecodeInstruction jump = *branch.instructions().begin();
    EXPECT_EQ(3u, jump.pc_offset());
    EXPECT_EQ(OperandWidth::Wide16, jump.width());
    EXPECT_EQ(Bytecode::JumpIfTrue, jump.encoded_opcode());
    EXPECT_EQ(Bytecode::JumpIfTrue, jump.semantic_opcode());
    EXPECT_EQ(7u, jump.continuation_pc_offset());
    EXPECT_EQ(11u, jump.next_pc_offset());
    EXPECT_EQ(20u, jump.jump_target_pc_offset());
    EXPECT_EQ(256, jump.operands()[0].value);
    EXPECT_NE(nullptr, jump.operator_cache());
    EXPECT_EQ((std::vector<BytecodeBlockId>{body.id(), exit.id()}),
              branch.successors());
    ASSERT_EQ(1u, branch.protected_spans().size());
    EXPECT_EQ(handler.id(), branch.protected_spans()[0].handler_block_id);
    EXPECT_EQ(1u, branch.protected_spans()[0].end_instruction);

    BytecodeInstruction tail = decode_instruction(*code, 7);
    EXPECT_EQ(Bytecode::FinishJumpIfTrue, tail.encoded_opcode());
    EXPECT_EQ(OperandWidth::Wide16, tail.width());
    EXPECT_FALSE(tail.continuation_pc_offset());
    EXPECT_EQ(jump.next_pc_offset(), tail.next_pc_offset());
    EXPECT_EQ(jump.jump_target_pc_offset(), tail.jump_target_pc_offset());

    BytecodeInstruction back = *body.instructions().rbegin();
    EXPECT_EQ(OperandWidth::Default, back.width());
    EXPECT_EQ(-17, back.operands()[0].value);
    EXPECT_EQ(3u, back.jump_target_pc_offset());
    EXPECT_EQ((std::vector<BytecodeBlockId>{branch.id()}), body.successors());
    EXPECT_EQ(INT32_MIN, (*body.instructions().begin()).operands()[0].value);
    EXPECT_EQ(UINT32_MAX, (*exit.instructions().begin()).operands()[0].value);
    EXPECT_EQ(INT16_MIN, (*handler.instructions().begin()).operands()[0].value);

    EXPECT_EQ("Code object:\n"
              "    0 Enter #0\n"
              "    3 Wide16 JumpIfTrue operator_ic[256], 20\n"
              "   11 Wide32 LdaSmi -2147483648\n"
              "   17 LoopJump 3\n"
              "   20 Wide32 LdaConstant c[4294967295]\n"
              "   26 Return\n"
              "   27 Wide16 LdaSmi -32768\n"
              "   31 Return\n"
              "Exception table:\n"
              "    3..11 -> 27\n",
              fmt::to_string(*code));
}

TEST(BytecodeDecoder, wide_method_registers_and_continuation_effects)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"pass\n");
    code->n_temporaries = 40002;
    code->interpreter_below_fp_slots = 40002 + FrameBelowFpSlots;
    constexpr uint8_t wide = uint8_t(Bytecode::Wide32);
    code->code = {wide, uint8_t(Bytecode::LoadMethod),
                  0x7f, 0xff,
                  0xff, 0xff,  // receiver -129
                  0,    0,
                  0,    0x80,  // name index 2^31
                  0,    0,
                  1,    0,  // cache index 65536
                  wide, uint8_t(Bytecode::FinishLoadMethod),
                  0xc0, 0x63,
                  0xff, 0xff};  // pair -40000
    code->source_offsets.resize(code->code.size());

    BytecodeInstruction method = decode_instruction(*code, 0);
    EXPECT_EQ(OperandWidth::Wide32, method.width());
    EXPECT_EQ(14u, method.continuation_pc_offset());
    EXPECT_EQ(20u, method.next_pc_offset());
    ASSERT_EQ(4u, method.operands().size());
    EXPECT_EQ(-129, method.operands()[0].value);
    EXPECT_EQ(0x80000000u, method.operands()[1].value);
    EXPECT_EQ(65536, method.operands()[2].value);
    EXPECT_EQ(-40000, method.operands()[3].value);
    EXPECT_EQ(-129, method.sources().front().frame_offset);
    EXPECT_EQ(-40000, method.destinations()[0].frame_offset);
    EXPECT_EQ(-40001, method.destinations()[1].frame_offset);

    BytecodeInstruction finish = decode_instruction(*code, 14);
    EXPECT_EQ(method.next_pc_offset(), finish.next_pc_offset());
    EXPECT_EQ(method.operands()[3].value, finish.operands()[0].value);
    EXPECT_TRUE(finish.sources().front().is_accumulator());
    EXPECT_EQ(-40001, finish.destinations()[1].frame_offset);

    EXPECT_EQ(
        "Code object:\n"
        "    0 Wide32 LoadMethod r124, c[2147483648], read_ic[65536], r39995\n",
        fmt::to_string(*code));
    fmt::memory_buffer buffer;
    auto out = std::back_inserter(buffer);
    fmt::formatter<CodeObject> formatter;
    EXPECT_EQ(20u, formatter.disassemble_instruction(*code, out, finish));
    EXPECT_EQ("   14 Wide32 FinishLoadMethod r39995\n", fmt::to_string(buffer));
}

TEST(BytecodeDisassembly, wide_register_spans)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"pass\n");
    code->n_temporaries = 600;
    code->interpreter_below_fp_slots = 600 + FrameBelowFpSlots;
    constexpr uint8_t wide = uint8_t(Bytecode::Wide16);
    code->code = {wide, uint8_t(Bytecode::CreateDict),
                  0x7f, 0xff,
                  0x80, 0,
                  wide, uint8_t(Bytecode::CallPositional),
                  0xfb, 0xff,
                  0x7f, 0xff,
                  0,    1,
                  1,    1,
                  wide, uint8_t(Bytecode::CallMethodPositional),
                  0x7f, 0xff,
                  0,    1,
                  2,    1};
    code->source_offsets.resize(code->code.size());
    EXPECT_EQ("Code object:\n"
              "    0 Wide16 CreateDict {r124..r379}\n"
              "    6 Wide16 CallPositional r0, {r124..r379}, call_ic[257]\n"
              "   16 Wide16 CallMethodPositional {r124..r381}, call_ic[258]\n",
              fmt::to_string(*code));
}

#ifndef NDEBUG
TEST(BytecodeDecoderDeathTest, rejects_mismatched_continuations)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"pass\n");
    code->code = {
        uint8_t(Bytecode::Wide16), uint8_t(Bytecode::ToBool),          0, 0,
        uint8_t(Bytecode::Wide32), uint8_t(Bytecode::FinishTruthiness)};
    code->source_offsets.resize(code->code.size());
    EXPECT_DEATH((void)decode_instruction(*code, 0), "continuation.width");
    code->code[4] = uint8_t(Bytecode::Wide16);
    code->code[5] = uint8_t(Bytecode::FinishTruthinessNot);
    EXPECT_DEATH((void)BytecodeDecoder(*code), "continuation.opcode");
}
#endif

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
    // The jump after the unconditional raise was discarded before the handler.
    std::span<const ProtectedSpan> spans = protected_block.protected_spans();
    ASSERT_EQ(1u, spans.size());
    EXPECT_EQ(handler.id(), spans.front().handler_block_id);
    EXPECT_EQ(protected_block.instructions().size(),
              spans.front().end_instruction);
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
    EXPECT_TRUE(decoder.blocks().front().protected_spans().empty());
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

    std::span<const ProtectedSpan> spans =
        decoder.blocks()[0].protected_spans();
    ASSERT_EQ(1u, spans.size());
    EXPECT_EQ(1u, spans[0].first_instruction);
    EXPECT_EQ(2u, spans[0].end_instruction);
    EXPECT_EQ(decoder.blocks()[1].id(), spans[0].handler_block_id);
    EXPECT_TRUE(decoder.blocks()[1].protected_spans().empty());
}

TEST(BytecodeDecoder, protected_spans_follow_exception_table_priority)
{
    test::VmTestContext context;
    CodeObject *code = context.compile_file(L"1\n2 << 3\n4\n5\n6\n7\n8\n9\n");
    std::vector<uint32_t> offsets;
    for(uint32_t pc = 0; pc < code->size();)
    {
        offsets.push_back(pc);
        pc = decode_instruction(*code, pc).next_pc_offset();
    }
    ASSERT_GE(offsets.size(), 9u);
    // A nested handler splits the outer range within the first block.
    // The outer range continues into the next block and shadows part of
    // the final range, which extends to the end of the code.
    code->exception_table.push_back({offsets[2], offsets[4], offsets[6]});
    code->exception_table.push_back({offsets[1], offsets[7], offsets[8]});
    code->exception_table.push_back(
        {offsets[3], static_cast<uint32_t>(code->size()), offsets[6]});

    BytecodeDecoder decoder(*code);
    ASSERT_EQ(3u, decoder.blocks().size());
    ASSERT_EQ(3u, decoder.blocks()[0].protected_spans().size());
    ASSERT_EQ(2u, decoder.blocks()[1].protected_spans().size());
    ASSERT_EQ(1u, decoder.blocks()[2].protected_spans().size());

    uint32_t index = 0;
    for(const BytecodeBlock &block: decoder.blocks())
    {
        BytecodeInstructionRange instructions = block.instructions();
        uint32_t first = instructions.begin().instruction_index();
        uint32_t previous_end = 0;
        for(const ProtectedSpan &span: block.protected_spans())
        {
            EXPECT_LE(previous_end, span.first_instruction);
            EXPECT_LT(span.first_instruction, span.end_instruction);
            EXPECT_LE(span.end_instruction, instructions.size());
            previous_end = span.end_instruction;
        }
        for(BytecodeInstructionIterator it = instructions.begin();
            it != instructions.end(); ++it)
        {
            ASSERT_EQ(index, it.instruction_index());
            ASSERT_EQ(offsets.at(index), (*it).pc_offset());
            const ExceptionTableEntry *handler =
                code->find_exception_handler(offsets[index]);
            BytecodeBlockId expected =
                handler == nullptr
                    ? BytecodeDecoder::InvalidBlockId
                    : find_block(decoder, handler->handler_pc).id();
            uint32_t local = index - first;
            BytecodeBlockId actual = BytecodeDecoder::InvalidBlockId;
            for(const ProtectedSpan &span: block.protected_spans())
                if(span.first_instruction <= local &&
                   local < span.end_instruction)
                    actual = span.handler_block_id;
            EXPECT_EQ(expected, actual) << "instruction " << index;
            ++index;
        }
    }
    EXPECT_EQ(offsets.size(), index);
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

TEST(BytecodeDecoder, iterates_each_block_in_both_directions)
{
    static_assert(
        std::ranges::bidirectional_range<const BytecodeInstructionRange>);
    test::VmTestContext context;
    CodeObject *code =
        context.compile_file(L"if flag:\n    1 << 4\nelse:\n    2 << 3\n");
    BytecodeDecoder decoder(*code);
    ASSERT_GT(decoder.blocks().size(), 1u);
    size_t operators = 0;
    for(const BytecodeBlock &block: decoder.blocks())
    {
        std::vector<uint32_t> expected;
        for(uint32_t pc = block.start_pc_offset(); pc < block.end_pc_offset();)
        {
            expected.push_back(pc);
            pc = decode_instruction(*code, pc).next_pc_offset();
        }
        ASSERT_FALSE(expected.empty());
        const auto instructions = block.instructions();
        EXPECT_EQ(expected.size(), instructions.size());
        auto it = instructions.begin();
        for(uint32_t pc: expected)
        {
            ASSERT_NE(it, instructions.end());
            EXPECT_EQ(pc, (*it++).pc_offset());
        }
        ASSERT_EQ(it, instructions.end());
        std::ranges::reverse(expected);
        std::vector<uint32_t> reverse;
        for(auto rit = instructions.rbegin(); rit != instructions.rend(); ++rit)
            reverse.push_back((*rit).pc_offset());
        EXPECT_EQ(expected, reverse);

        reverse.clear();
        for(const auto &instruction: std::views::reverse(block.instructions()))
        {
            reverse.push_back(instruction.pc_offset());
            if(instruction.encoded_opcode() == Bytecode::LShiftSmi)
            {
                ++operators;
                EXPECT_NE(nullptr, instruction.operator_cache());
                EXPECT_TRUE(instruction.continuation_pc_offset().has_value());
            }
        }
        EXPECT_EQ(expected, reverse);
    }
    EXPECT_EQ(2u, operators);
}

TEST(BytecodeDecoder, decrement_end_after_unreachable_block_is_discarded)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    TValue<String> name =
        context.vm().get_or_create_interned_string_value(L"<skip>");
    CodeObjectBuilder builder(
        &context.vm(), nullptr,
        TValue<ModuleObject>::from_oop(context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value())),
        nullptr, name);
    JumpTarget target(&builder);
    builder.emit_lda_true(0).value();
    builder.emit_jump(0, target).value();
    builder.emit_lda_none(0).value();
    target.resolve().value();
    uint32_t return_pc = builder.emit_return(0).value();
    BytecodeDecoder decoder(*builder.finalize().value());
    ASSERT_EQ(2u, decoder.blocks().size());
    const auto instructions = decoder.blocks().back().instructions();
    auto it = instructions.end();
    EXPECT_EQ(instructions.end(), it--);
    ASSERT_EQ(instructions.begin(), it);
    EXPECT_EQ(return_pc, (*it).pc_offset());
    EXPECT_EQ(instructions.end(), ++it);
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
        builder.emit_create_list(0, list_reg[0], 0).value();
        builder.emit_star(0, list_reg[0]).value();
        builder.emit_lda_smi(0, 42).value();
        builder.emit_list_append(0, list_reg[0]).value();
        builder.emit_list_to_tuple(0, list_reg[0]).value();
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
                        builder.emit_create_list(0, source[0], 0).value();
                    else
                        builder.emit_create_tuple(0, source[0], 0).value();
                    builder.emit_star(0, source[0]).value();
                    builder.emit_lda_smi(0, 42).value();
                    if(opcode == Bytecode::ToExactTuple)
                        builder.emit_to_exact_tuple(0, source[0]).value();
                    else
                        builder.emit_to_exact_list(0, source[0]).value();
                    if(return_source)
                        builder.emit_ldar(0, source[0]).value();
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
        builder.emit_create_list(0, destination[0], 0).value();
        builder.emit_star(0, destination[0]).value();
        builder.emit_create_tuple(0, destination[0], 0).value();
        builder.emit_list_extend(0, destination[0]).value();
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
    uint32_t source_idx = builder.allocate_constant(source.raw_value()).value();
    uint32_t empty_idx = builder.allocate_constant(empty.raw_value()).value();
    uint32_t new_key =
        builder
            .allocate_constant(
                context.vm().get_or_create_interned_string_value(L"added"))
            .value();
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 7);
        builder.emit_lda_none(0).value();
        builder.emit_star(0, regs[0]).value();
        builder.emit_lda_constant(0, source_idx).value();
        builder.emit_build_call_keywords(0, regs[0], regs[1]).value();
        builder.emit_lda_smi(0, 0).value();
        builder.emit_star(0, regs[2]).value();
        builder.emit_dict_next_entry(0, regs[1], regs[2], regs[3]).value();
        builder
            .emit_dict_try_string_keyed_insert_if_absent(0, regs[1], regs[3],
                                                         regs[4], regs[6])
            .value();
        builder.emit_lda_constant(0, empty_idx).value();
        builder.emit_merge_call_keywords(0, regs[0], regs[1]).value();
        builder.emit_add_call_keyword(0, regs[0], regs[1], new_key, regs[4])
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
    for(uint32_t i = 0; i < 3; ++i)
        EXPECT_EQ(local_register(3 + i),
                  next.destinations()[1 + i].frame_offset);
    auto insert =
        find_instruction(*code, Bytecode::DictTryStringKeyedInsertIfAbsent);
    ASSERT_EQ(3u, insert.sources().size());
    ASSERT_EQ(2u, insert.destinations().size());
    EXPECT_EQ(Value::None(), context.thread()->run_clovervm_code_object(code));
    EXPECT_EQ(1u, source.extract()->size());
}

TEST(BytecodeBuilder, empty_temporary_range_grows_contiguously)
{
    using TemporaryReg = CodeObjectBuilder::TemporaryReg;
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    for(uint32_t prefix_size: {1u, 2u})
    {
        CodeObjectBuilder builder(
            &context.vm(), nullptr, context.vm().global_builtins_module(),
            nullptr,
            context.vm().get_or_create_interned_string_value(L"<call-range>"));
        {
            TemporaryReg prefix(builder, prefix_size);
            RegisterIndex first_free = prefix[prefix_size - 1] - 1;
            {
                TemporaryReg args(builder, 0);
                {
                    TemporaryReg scratch(builder);
                    EXPECT_EQ(first_free, scratch[0]);
                }
                RegisterIndex first = args.append();
                EXPECT_EQ(first_free, first);
                EXPECT_EQ(first, args[0]);
                {
                    TemporaryReg scratch(builder);
                    EXPECT_EQ(first - 1, scratch[0]);
                }
                TemporaryReg moved(std::move(args));
                EXPECT_EQ(first - 1, moved.append());
                EXPECT_EQ(first - 2, moved.append());
                EXPECT_EQ(first, moved[0]);
                EXPECT_EQ(first - 2, moved[2]);
            }
            TemporaryReg restored(builder);
            EXPECT_EQ(first_free, restored[0]);
        }
        builder.emit_return(0).value();
        CodeObject *code = builder.finalize().value();
        EXPECT_EQ(prefix_size + 3, code->n_temporaries);
        EXPECT_EQ(prefix_size == 1 ? 4 : 6,
                  decode_instruction(*code, 0).operands()[0].value);
    }
}

TEST(BytecodeBuilder, keyword_values_can_precede_or_follow_call_arguments)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<keyword-layout>"));
    StackRoot<TValue<Tuple>> names(thread, thread->make_object_value<Tuple>(1));
    names.extract()->initialize_item_unchecked(
        thread, 0,
        context.vm().get_or_create_interned_string_value(L"flag").raw_value());
    uint32_t names_idx =
        builder.allocate_constant(names.value().raw_value()).value();
    uint32_t before, after, keyword_only, function;
    {
        CodeObjectBuilder::TemporaryReg regs(builder, 4);
        before =
            builder
                .emit_call_method_keyword(0, regs[1], 1, regs[0], 1, names_idx)
                .value();
        after =
            builder
                .emit_call_method_keyword(0, regs[0], 1, regs[3], 1, names_idx)
                .value();
        keyword_only =
            builder
                .emit_call_method_keyword(0, regs[0], 0, regs[2], 1, names_idx)
                .value();
        function = builder
                       .emit_call_keyword(0, regs[0], regs[1], 1, regs[2], 1,
                                          names_idx)
                       .value();
    }
    builder.emit_return(0).value();
    CodeObject *code = builder.finalize().value();
    auto check = [&](uint32_t pc, size_t count, int32_t keyword_offset) {
        BytecodeInstruction call = decode_instruction(*code, pc);
        ASSERT_EQ(count, call.sources().size());
        EXPECT_EQ(keyword_offset, call.sources().back().frame_offset);
    };
    check(before, 4, -5);
    check(after, 4, -8);
    check(keyword_only, 3, -7);
    check(function, 3, -7);
}

#ifndef NDEBUG
TEST(BytecodeBuilderDeathTest, keyword_values_must_fit_and_avoid_live_arguments)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<keyword-bounds>"));
    CodeObjectBuilder::TemporaryReg regs(builder, 4);
    EXPECT_DEATH(
        (void)builder.emit_call_keyword(0, regs[0], regs[1], 2, regs[2], 1, 0),
        "first_kw_value_reg");
    EXPECT_DEATH(
        (void)builder.emit_call_keyword(0, regs[0], regs[1], 1, regs[3], 2, 0),
        "temporary_reg");
    EXPECT_DEATH(
        (void)builder.emit_call_method_keyword(0, regs[1], 1, regs[0], 2, 0),
        "first_kw_value_reg");
    EXPECT_DEATH(
        (void)builder.emit_call_method_keyword(0, regs[0], 0, regs[1], 1, 0),
        "first_kw_value_reg");
    EXPECT_DEATH(
        (void)builder.emit_call_method_keyword(0, regs[0], 1, regs[2], 1, 0),
        "first_kw_value_reg");
}

TEST(BytecodeBuilderDeathTest, call_argument_span_must_fit_allocated_registers)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<call-bounds>"));
    CodeObjectBuilder::TemporaryReg regs(builder, 2);
    EXPECT_DEATH((void)builder.emit_call_positional(0, regs[0], regs[1], 2),
                 "temporary_reg");
}

TEST(BytecodeBuilderDeathTest, explicit_ranges_require_temporaries)
{
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    Scope *scope =
        context.thread()->make_internal_raw<Scope>(context.thread(), nullptr);
    CodeObjectBuilder builder(
        context.thread(), nullptr, context.vm().global_builtins_module(), scope,
        context.vm().get_or_create_interned_string_value(L"<ranges>"));
    builder.configure_positional_function(2);
    scope->reserve_empty_slots(context.thread(), 1);
    CodeObjectBuilder::TemporaryReg regs(builder, 2);
    EXPECT_DEATH((void)builder.emit_create_tuple(0, parameter_register(0), 2),
                 "first_temporary_reg");
    EXPECT_DEATH((void)builder.emit_create_tuple(0, local_register(0), 2),
                 "first_temporary_reg");
}

TEST(BytecodeBuilderDeathTest, append_requires_topmost_range)
{
    using TemporaryReg = CodeObjectBuilder::TemporaryReg;
    test::VmTestContext context;
    ThreadState::ActivationScope activation(context.thread());
    CodeObjectBuilder builder(
        &context.vm(), nullptr, context.vm().global_builtins_module(), nullptr,
        context.vm().get_or_create_interned_string_value(L"<call-range>"));
    TemporaryReg args(builder, 0);
    {
        TemporaryReg scratch(builder);
        EXPECT_DEATH((void)args.append(), "temporary_reg");
    }
    (void)args.append();
    TemporaryReg scratch(builder);
    EXPECT_DEATH((void)args.append(), "temporary_reg");
}
#endif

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
    EXPECT_EQ(4, enter.operands()[0].value);
    EXPECT_TRUE(enter.sources().empty());
    ASSERT_EQ(3u, enter.destinations().size());
    for(uint32_t i = 0; i < 3; ++i)
        EXPECT_EQ(local_register(i), enter.destinations()[i].frame_offset);
    EXPECT_EQ(3u, jump_pc);
    EXPECT_EQ(return_pc,
              decode_instruction(*code, jump_pc).jump_target_pc_offset());
}
