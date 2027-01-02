#include "jit/aarch64_assembler.h"
#include "jit_code_cache_test_support.h"
#include "runtime/machine_address_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

namespace cl::jit
{
    namespace
    {
        using test_support::CacheAndPlatform;

        static_assert(std::is_constructible_v<XRegisterOrSP, XRegister>);
        static_assert(std::is_constructible_v<XRegisterOrZero, XRegister>);
        static_assert(std::is_constructible_v<XRegisterOrSP, XSP>);
        static_assert(!std::is_constructible_v<XRegisterOrSP, XZero>);
        static_assert(std::is_constructible_v<XRegisterOrZero, XZero>);
        static_assert(!std::is_constructible_v<XRegisterOrZero, XSP>);
        static_assert(!std::is_constructible_v<XRegisterOrSP, WRegister>);
        static_assert(DRegister(31).encoding() == 31);
        using V4SRegister = SIMDVectorRegister<SIMDRegisterWidth::Bits128,
                                               SIMDElementWidth::Bits32>;
        static_assert(V4SRegister(31).encoding() == 31);
        static_assert(!std::is_same_v<DRegister, V4SRegister>);

        uint32_t instruction_at(const void *code, size_t index)
        {
            uint32_t result;
            std::memcpy(&result,
                        static_cast<const uint8_t *>(code) +
                            index * sizeof(uint32_t),
                        sizeof(result));
            return result;
        }

        CodeAllocation
        take_allocation(Result<CodeAllocation, JitCodeError> result)
        {
            EXPECT_TRUE(result);
            return std::move(result).value();
        }
    }  // namespace

    TEST(AArch64Assembler, EncodesFrameRecordsAndFixedOffsetPairs)
    {
        uint32_t instructions[6] = {};
        AArch64BufferAssembler assembler(instructions);
        assembler.push_frame_record();
        assembler.pop_frame_record();
        assembler.emit_load_store_pair(LoadStoreOp::Load, XRegister(0),
                                       XRegister(1), xsp, 16);
        assembler.emit_load_store_pair(LoadStoreOp::Store, DRegister(0),
                                       DRegister(1), xsp, 16);

        EXPECT_EQ(0xa9bf7bfdu, instructions[0]);  // stp x29, x30, [sp, #-16]!
        EXPECT_EQ(0x910003fdu, instructions[1]);  // mov x29, sp
        EXPECT_EQ(0x910003bfu, instructions[2]);  // mov sp, x29
        EXPECT_EQ(0xa8c17bfdu, instructions[3]);  // ldp x29, x30, [sp], #16
        EXPECT_EQ(0xa94107e0u, instructions[4]);  // ldp x0, x1, [sp, #16]
        EXPECT_EQ(0x6d0107e0u, instructions[5]);  // stp d0, d1, [sp, #16]
    }

    TEST(AArch64Assembler, EncodesRepresentativeExactInstructions)
    {
        uint32_t instructions[27] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_arithmetic_imm12(ArithmeticOp::Add, XRegister(5),
                                        XRegister(6), 42);
        assembler.emit_arithmetic_imm12(ArithmeticOp::Add, xsp, xsp, 1,
                                        AddImmediateShift::Twelve);
        assembler.emit_load_store_unsigned_offset(LoadStoreOp::Load,
                                                  XRegister(5), xsp, 24);
        assembler.emit_load_store_unsigned_offset(
            LoadStoreOp::Store, XRegister(5), XRegister(6), 24);
        assembler.emit_load_store_unscaled(LoadStoreOp::Load, XRegister(5),
                                           XRegister(6), -8);
        assembler.emit_move_wide_imm16(MoveWideOp::Movz, XRegister(5), 0x1234,
                                       MoveWideHalfword::Bits16);
        assembler.emit_move_wide_imm16(MoveWideOp::Movk, XRegister(5), 0xabcd,
                                       MoveWideHalfword::Bits48);
        assembler.emit_b_conditional_immediate(AArch64Condition::Equal, 8);
        assembler.emit_arithmetic_imm12(ArithmeticOp::Add, WRegister(5),
                                        WRegister(6), 42);
        assembler.emit_load_store_unsigned_offset(
            LoadStoreOp::Load, WRegister(5), XRegister(6), 12);
        assembler.emit_move_wide_imm16(MoveWideOp::Movz, WRegister(5), 0x1234,
                                       MoveWideHalfword::Bits16);
        assembler.emit_move_wide_imm16(MoveWideOp::Movk, WRegister(5), 0xabcd,
                                       MoveWideHalfword::Bits16);
        assembler.emit_arithmetic_imm12(ArithmeticOp::Subs, xzr, XRegister(5),
                                        1);
        assembler.emit_logical_reg(LogicalOp::Orr, XRegister(5), XRegister(6),
                                   XRegister(7));
        assembler.emit_logical_reg(LogicalOp::Ands, WRegister(5), WRegister(6),
                                   WRegister(7), InvertMode::Invert);
        assembler.emit_conditional_select(AArch64Condition::Equal, XRegister(5),
                                          XRegister(6), XRegister(7));
        assembler.emit_conditional_select(AArch64Condition::NotEqual,
                                          WRegister(5), WRegister(6),
                                          WRegister(7));
        assembler.emit_adr_immediate_21(XRegister(5), -4);
        assembler.emit_logical_imm(LogicalOp::And, XRegister(16), XRegister(0),
                                   0x1f);
        assembler.emit_logical_imm(LogicalOp::Ands, xzr, XRegister(0), 0x1f);
        assembler.emit_logical_reg(LogicalOp::Ands, xzr, XRegister(0),
                                   XRegister(16));
        assembler.emit_arithmetic_imm12(ArithmeticOp::Subs, xzr, XRegister(16),
                                        4);
        assembler.emit_multiply_accumulate(MultiplyAccumulateOp::Madd,
                                           XRegister(5), XRegister(6),
                                           XRegister(7), XRegister(8));
        assembler.emit_multiply_accumulate(MultiplyAccumulateOp::Madd,
                                           XRegister(5), XRegister(6),
                                           XRegister(7), xzr);
        assembler.emit_multiply_high(MultiplyHighOp::Smulh, XRegister(11),
                                     XRegister(11), XRegister(12));
        assembler.emit_multiply_high(MultiplyHighOp::Umulh, XRegister(11),
                                     XRegister(11), XRegister(12));
        assembler.emit_signed_bitfield_move(XRegister(12), XRegister(20), 5,
                                            63);

        EXPECT_EQ(0x9100a8c5, instructions[0]);
        EXPECT_EQ(0x914007ff, instructions[1]);
        EXPECT_EQ(0xf9400fe5, instructions[2]);
        EXPECT_EQ(0xf9000cc5, instructions[3]);
        EXPECT_EQ(0xf85f80c5, instructions[4]);
        EXPECT_EQ(0xd2a24685, instructions[5]);
        EXPECT_EQ(0xf2f579a5, instructions[6]);
        EXPECT_EQ(0x54000040, instructions[7]);
        EXPECT_EQ(0x1100a8c5, instructions[8]);
        EXPECT_EQ(0xb9400cc5, instructions[9]);
        EXPECT_EQ(0x52a24685, instructions[10]);
        EXPECT_EQ(0x72b579a5, instructions[11]);
        EXPECT_EQ(0xf10004bf, instructions[12]);
        EXPECT_EQ(0xaa0700c5, instructions[13]);
        EXPECT_EQ(0x6a2700c5, instructions[14]);
        EXPECT_EQ(0x9a8700c5, instructions[15]);
        EXPECT_EQ(0x1a8710c5, instructions[16]);
        EXPECT_EQ(0x10ffffe5, instructions[17]);
        EXPECT_EQ(0x92401010, instructions[18]);
        EXPECT_EQ(0xf240101f, instructions[19]);
        EXPECT_EQ(0xea10001f, instructions[20]);
        EXPECT_EQ(0xf100121f, instructions[21]);
        EXPECT_EQ(0x9b0720c5, instructions[22]);
        EXPECT_EQ(0x9b077cc5, instructions[23]);
        EXPECT_EQ(0x9b4c7d6b, instructions[24]);
        EXPECT_EQ(0x9bcc7d6b, instructions[25]);
        EXPECT_EQ(0x9345fe8c, instructions[26]);
    }

    TEST(AArch64Assembler, EncodesVariableShiftsAndCountLeadingSignBits)
    {
        uint32_t instructions[3] = {};
        AArch64BufferAssembler assembler(instructions);
        assembler.emit_variable_shift(VariableShiftOp::Asrv, XRegister(5),
                                      XRegister(6), XRegister(7));
        assembler.emit_variable_shift(VariableShiftOp::Lslv, XRegister(5),
                                      XRegister(6), XRegister(7));
        assembler.emit_count_leading_sign_bits(XRegister(17), XRegister(13));

        EXPECT_EQ(0x9ac728c5u, instructions[0]);  // asrv x5, x6, x7
        EXPECT_EQ(0x9ac720c5u, instructions[1]);  // lslv x5, x6, x7
        EXPECT_EQ(0xdac015b1u, instructions[2]);  // cls x17, x13
    }

    TEST(AArch64Assembler, EncodesDivisionAndMultiplySubtract)
    {
        uint32_t instructions[3] = {};
        AArch64BufferAssembler assembler(instructions);
        assembler.emit_divide(DivideOp::Udiv, XRegister(16), XRegister(19),
                              XRegister(4));
        assembler.emit_divide(DivideOp::Sdiv, XRegister(16), XRegister(19),
                              XRegister(4));
        assembler.emit_multiply_accumulate(MultiplyAccumulateOp::Msub,
                                           XRegister(17), XRegister(16),
                                           XRegister(4), XRegister(19));

        EXPECT_EQ(0x9ac40a70u, instructions[0]);  // udiv x16, x19, x4
        EXPECT_EQ(0x9ac40e70u, instructions[1]);  // sdiv x16, x19, x4
        EXPECT_EQ(0x9b04ce11u, instructions[2]);  // msub x17, x16, x4, x19
    }

    TEST(AArch64Assembler, EmitsOrdinaryInstructionsIntoMachineCodeEmitter)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();

        assembler.mov(XRegister(5), 0x123400005678ULL);

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0xd28acf05, instruction_at(code, 0));
        EXPECT_EQ(0xf2c24685, instruction_at(code, 1));
    }

    TEST(AArch64Assembler, EncodesScalarFloatingPointBinaryInstructions)
    {
        uint32_t instructions[12] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_fp_binary(FPBinaryOp::Add, HRegister(0), HRegister(1),
                                 HRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Add, SRegister(0), SRegister(1),
                                 SRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Mul, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Div, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Add, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Sub, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Max, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Min, DRegister(0), DRegister(1),
                                 DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::MaxNumber, DRegister(0),
                                 DRegister(1), DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::MinNumber, DRegister(0),
                                 DRegister(1), DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::NegatedMul, DRegister(0),
                                 DRegister(1), DRegister(2));
        assembler.emit_fp_binary(FPBinaryOp::Add, DRegister(31), DRegister(30),
                                 DRegister(29));

        EXPECT_EQ(0x1ee22820u, instructions[0]);
        EXPECT_EQ(0x1e222820u, instructions[1]);
        EXPECT_EQ(0x1e620820u, instructions[2]);
        EXPECT_EQ(0x1e621820u, instructions[3]);
        EXPECT_EQ(0x1e622820u, instructions[4]);
        EXPECT_EQ(0x1e623820u, instructions[5]);
        EXPECT_EQ(0x1e624820u, instructions[6]);
        EXPECT_EQ(0x1e625820u, instructions[7]);
        EXPECT_EQ(0x1e626820u, instructions[8]);
        EXPECT_EQ(0x1e627820u, instructions[9]);
        EXPECT_EQ(0x1e628820u, instructions[10]);
        EXPECT_EQ(0x1e7d2bdfu, instructions[11]);
    }

    TEST(AArch64Assembler, EncodesScalarFloatingPointUnaryInstructions)
    {
        uint32_t instructions[14] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_fp_unary(FPUnaryOp::Mov, HRegister(0), HRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Mov, SRegister(0), SRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Mov, DRegister(0), DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Abs, DRegister(0), DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Neg, DRegister(0), DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Sqrt, DRegister(0), DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundNearestEven, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundPlusInfinity, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundMinusInfinity, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundTowardZero, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundNearestAway, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundCurrentExact, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::RoundCurrent, DRegister(0),
                                DRegister(1));
        assembler.emit_fp_unary(FPUnaryOp::Mov, DRegister(31), DRegister(30));

        EXPECT_EQ(0x1ee04020u, instructions[0]);
        EXPECT_EQ(0x1e204020u, instructions[1]);
        EXPECT_EQ(0x1e604020u, instructions[2]);
        EXPECT_EQ(0x1e60c020u, instructions[3]);
        EXPECT_EQ(0x1e614020u, instructions[4]);
        EXPECT_EQ(0x1e61c020u, instructions[5]);
        EXPECT_EQ(0x1e644020u, instructions[6]);
        EXPECT_EQ(0x1e64c020u, instructions[7]);
        EXPECT_EQ(0x1e654020u, instructions[8]);
        EXPECT_EQ(0x1e65c020u, instructions[9]);
        EXPECT_EQ(0x1e664020u, instructions[10]);
        EXPECT_EQ(0x1e674020u, instructions[11]);
        EXPECT_EQ(0x1e67c020u, instructions[12]);
        EXPECT_EQ(0x1e6043dfu, instructions[13]);
    }

    TEST(AArch64Assembler, EncodesF64Immediates)
    {
        uint32_t instructions[7] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_fmov_immediate(DRegister(0), 0x70);
        assembler.emit_fmov_immediate(DRegister(1), 0x00);
        assembler.emit_fmov_immediate(DRegister(2), 0x60);
        assembler.emit_fmov_immediate(DRegister(3), 0xf0);
        assembler.emit_fmov_immediate(DRegister(4), 0x78);
        assembler.emit_fmov_immediate(DRegister(5), 0x40);
        assembler.emit_fmov_immediate(DRegister(6), 0x3f);

        EXPECT_EQ(0x1e6e1000u, instructions[0]);
        EXPECT_EQ(0x1e601001u, instructions[1]);
        EXPECT_EQ(0x1e6c1002u, instructions[2]);
        EXPECT_EQ(0x1e7e1003u, instructions[3]);
        EXPECT_EQ(0x1e6f1004u, instructions[4]);
        EXPECT_EQ(0x1e681005u, instructions[5]);
        EXPECT_EQ(0x1e67f006u, instructions[6]);
    }

    TEST(AArch64Assembler, Encodes64BitMaskMOVI)
    {
        uint32_t instructions[3] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_movi_64bit_mask(DRegister(0), 0x00);
        assembler.emit_movi_64bit_mask(DRegister(3), 0x81);
        assembler.emit_movi_64bit_mask(DRegister(31), 0xff);

        EXPECT_EQ(0x2f00e400u, instructions[0]);
        EXPECT_EQ(0x2f04e423u, instructions[1]);
        EXPECT_EQ(0x2f07e7ffu, instructions[2]);
    }

    TEST(AArch64Assembler, RecognizesExactlyExpandedF64Immediates)
    {
        for(uint16_t immediate = 0; immediate <= UINT8_MAX; ++immediate)
        {
            uint8_t imm8 = static_cast<uint8_t>(immediate);
            EXPECT_EQ(imm8, aarch64_detail::try_encode_f64_immediate(
                                aarch64_detail::expand_f64_immediate(imm8)));
        }

        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x0000000000000000}));
        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x8000000000000000}));
        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x7ff0000000000000}));
        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x7ff8000000000000}));
        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x3fb999999999999a}));
        EXPECT_FALSE(aarch64_detail::try_encode_f64_immediate(
            uint64_t{0x3fe3333333333333}));
    }

    TEST(AArch64Assembler, EncodesScalarFloatingPointComparisons)
    {
        uint32_t instructions[7] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_fp_compare(HRegister(0), HRegister(1));
        assembler.emit_fp_compare(SRegister(0), SRegister(1));
        assembler.emit_fp_compare(DRegister(0), DRegister(1));
        assembler.emit_fp_compare(DRegister(2), DRegister(3),
                                  FPCompareMode::Signaling);
        assembler.emit_fp_compare_zero(DRegister(4));
        assembler.emit_fp_compare_zero(DRegister(5), FPCompareMode::Signaling);
        assembler.emit_fp_compare(DRegister(31), DRegister(30));

        EXPECT_EQ(0x1ee12000u, instructions[0]);
        EXPECT_EQ(0x1e212000u, instructions[1]);
        EXPECT_EQ(0x1e612000u, instructions[2]);
        EXPECT_EQ(0x1e632050u, instructions[3]);
        EXPECT_EQ(0x1e602088u, instructions[4]);
        EXPECT_EQ(0x1e6020b8u, instructions[5]);
        EXPECT_EQ(0x1e7e23e0u, instructions[6]);
    }

    TEST(AArch64Assembler, EncodesScalarIntegerFloatingPointConversions)
    {
        uint32_t instructions[4] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_signed_integer_to_fp(DRegister(0), XRegister(1));
        assembler.emit_signed_integer_to_fp(SRegister(2), WRegister(3));
        assembler.emit_fp_to_signed_integer_toward_zero(XRegister(6),
                                                        DRegister(7));
        assembler.emit_fp_to_signed_integer_toward_zero(WRegister(8),
                                                        SRegister(9));

        EXPECT_EQ(0x9e620020u, instructions[0]);
        EXPECT_EQ(0x1e220062u, instructions[1]);
        EXPECT_EQ(0x9e7800e6u, instructions[2]);
        EXPECT_EQ(0x1e380128u, instructions[3]);
    }

    TEST(AArch64Assembler, EncodesScalarSIMDLoadStoreInstructions)
    {
        uint32_t instructions[12] = {};
        AArch64BufferAssembler assembler(instructions);

        assembler.emit_load_store(LoadStoreOp::Store, BRegister(0),
                                  XRegister(1), 3);
        assembler.emit_load_store(LoadStoreOp::Load, BRegister(2), XRegister(3),
                                  4);
        assembler.emit_load_store(LoadStoreOp::Store, HRegister(4),
                                  XRegister(5), 6);
        assembler.emit_load_store(LoadStoreOp::Load, HRegister(6), XRegister(7),
                                  8);
        assembler.emit_load_store(LoadStoreOp::Store, SRegister(8),
                                  XRegister(9), 12);
        assembler.emit_load_store(LoadStoreOp::Load, SRegister(10),
                                  XRegister(11), 16);
        assembler.emit_load_store(LoadStoreOp::Store, DRegister(12),
                                  XRegister(13), 24);
        assembler.emit_load_store(LoadStoreOp::Load, DRegister(14),
                                  XRegister(15), 32);
        assembler.emit_load_store(LoadStoreOp::Store, BRegister(16),
                                  XRegister(17), -1);
        assembler.emit_load_store(LoadStoreOp::Load, HRegister(18),
                                  XRegister(19), -2);
        assembler.emit_load_store(LoadStoreOp::Store, SRegister(20),
                                  XRegister(21), -4);
        assembler.emit_load_store(LoadStoreOp::Load, DRegister(22),
                                  XRegister(23), -8);

        EXPECT_EQ(0x3d000c20u, instructions[0]);
        EXPECT_EQ(0x3d401062u, instructions[1]);
        EXPECT_EQ(0x7d000ca4u, instructions[2]);
        EXPECT_EQ(0x7d4010e6u, instructions[3]);
        EXPECT_EQ(0xbd000d28u, instructions[4]);
        EXPECT_EQ(0xbd40116au, instructions[5]);
        EXPECT_EQ(0xfd000dacu, instructions[6]);
        EXPECT_EQ(0xfd4011eeu, instructions[7]);
        EXPECT_EQ(0x3c1ff230u, instructions[8]);
        EXPECT_EQ(0x7c5fe272u, instructions[9]);
        EXPECT_EQ(0xbc1fc2b4u, instructions[10]);
        EXPECT_EQ(0xfc5f82f6u, instructions[11]);
    }

    TEST(AArch64Assembler, EmitsMacroInstructionsThroughEncodingFamilies)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();

        assembler.mov(XRegister(5), XRegister(6));
        assembler.mvn(XRegister(5), XRegister(6));
        assembler.neg(XRegister(5), XRegister(6));
        assembler.cmp(XRegister(5), XRegister(6));
        assembler.cmn(XRegister(5), XRegister(6));
        assembler.ldr(XRegister(5), XRegister(6), 24);
        assembler.str(XRegister(5), XRegister(6), -8);

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0xaa0603e5, instruction_at(code, 0));
        EXPECT_EQ(0xaa2603e5, instruction_at(code, 1));
        EXPECT_EQ(0xcb0603e5, instruction_at(code, 2));
        EXPECT_EQ(0xeb0600bf, instruction_at(code, 3));
        EXPECT_EQ(0xab0600bf, instruction_at(code, 4));
        EXPECT_EQ(0xf9400cc5, instruction_at(code, 5));
        EXPECT_EQ(0xf81f80c5, instruction_at(code, 6));
    }

    TEST(AArch64Assembler, LoadsUnsignedByteAtPageBoundaries)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        assembler.ldrb(WRegister(16), XRegister(16));
        assembler.ldrb(WRegister(5), xsp, 4095);
        CodeAllocation allocation =
            take_allocation(assembler.emitter().finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0x39400210u, instruction_at(code, 0));
        EXPECT_EQ(0x397fffe5u, instruction_at(code, 1));
    }

    TEST(AArch64Assembler, RelaxesNearAndFarConditionalBranches)
    {
        {
            CacheAndPlatform fixture(16);
            AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
            Label target = assembler.emitter().make_label();
            assembler.b(AArch64Condition::Equal, target);
            assembler.mov(XRegister(0), XRegister(1));
            assembler.emitter().resolve(target);
            assembler.emit_ret();

            CodeAllocation allocation =
                take_allocation(assembler.emitter().finalize(*fixture.cache));
            EXPECT_EQ(0x54000040u,
                      instruction_at(allocation.writable_code().data(), 0));
        }

        {
            constexpr size_t PaddingSize = 1024 * 1024;
            CacheAndPlatform fixture(16, 2 * PaddingSize);
            AArch64MacroAssembler assembler(
                AArch64ValuePoolMode::FarPageRelative);
            Label target = assembler.emitter().make_label();
            assembler.b(AArch64Condition::Equal, target);
            std::vector<std::byte> padding(PaddingSize);
            assembler.emitter().emit_bytes(padding.data(), padding.size());
            assembler.emitter().resolve(target);
            assembler.emit_ret();

            CodeAllocation allocation =
                take_allocation(assembler.emitter().finalize(*fixture.cache));
            const void *code = allocation.writable_code().data();
            EXPECT_EQ(0x54000041u, instruction_at(code, 0));
            uint32_t expected_branch =
                0x14000000u |
                (static_cast<uint32_t>((PaddingSize + 4) >> 2) & 0x3ffffffu);
            EXPECT_EQ(expected_branch, instruction_at(code, 1));
        }
    }

    TEST(AArch64Assembler, CompareAndBranchZeroSkipsRelaxedCallAndBranchesBack)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler a(AArch64ValuePoolMode::NearLiteral);
        Label start = a.emitter().make_label();
        Label resume = a.emitter().make_label();
        a.emitter().resolve(start);
        a.cbz(WRegister(16), resume);
        a.bl(cl::detail::MachineAddressAccess::from_bits(0x1234000000005678));
        a.emitter().resolve(resume);
        a.cbz(WRegister(5), start);
        a.cbnz(WRegister(7), start);
        a.cbz(XRegister(5), start);
        a.cbnz(XRegister(7), start);
        auto allocation = take_allocation(a.emitter().finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0x340000d0u, instruction_at(code, 0));  // cbz w16, +24
        EXPECT_EQ(0xd63f0200u, instruction_at(code, 5));  // blr x16
        EXPECT_EQ(0x34ffff45u, instruction_at(code, 6));  // cbz w5, -24
        EXPECT_EQ(0x35ffff27u, instruction_at(code, 7));  // cbnz w7, -28
        EXPECT_EQ(0xb4ffff05u, instruction_at(code, 8));  // cbz x5, -32
        EXPECT_EQ(0xb5fffee7u, instruction_at(code, 9));  // cbnz x7, -36
    }

    TEST(AArch64Assembler, TestBitBranchesRelaxBeyondSigned14BitRange)
    {
        constexpr size_t padding_size = 32 * 1024;
        CacheAndPlatform fixture(16, 2 * padding_size);
        AArch64MacroAssembler a(AArch64ValuePoolMode::NearLiteral);
        Label near = a.emitter().make_label();
        Label far = a.emitter().make_label();
        a.emitter().resolve(near);
        a.tbz(XRegister(3), 4, far);
        a.tbnz(XRegister(5), 63, near);
        std::vector<std::byte> padding(padding_size);
        a.emitter().emit_bytes(padding.data(), padding.size());
        a.emitter().resolve(far);
        a.emit_ret();
        auto allocation = take_allocation(a.emitter().finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0x37200043u, instruction_at(code, 0));  // tbnz w3, #4, +8
        EXPECT_EQ(0x14002002u, instruction_at(code, 1));  // b far
        EXPECT_EQ(0xb7ffffc5u, instruction_at(code, 2));  // tbnz x5, #63, -8
    }

    TEST(AArch64Assembler, RelaxesDistantCompareAndBranchZero)
    {
        constexpr size_t PaddingSize = 1024 * 1024;
        CacheAndPlatform fixture(16, 2 * PaddingSize);
        AArch64MacroAssembler a(AArch64ValuePoolMode::FarPageRelative);
        Label target = a.emitter().make_label();
        a.cbz(WRegister(7), target);
        a.cbnz(XRegister(9), target);
        std::vector<std::byte> padding(PaddingSize);
        a.emitter().emit_bytes(padding.data(), padding.size());
        a.emitter().resolve(target);
        a.emit_ret();
        auto allocation = take_allocation(a.emitter().finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0x35000047u, instruction_at(code, 0));  // cbnz w7, +8
        EXPECT_EQ(0x14040003u, instruction_at(code, 1));  // b target
        EXPECT_EQ(0xb4000049u, instruction_at(code, 2));  // cbz x9, +8
        EXPECT_EQ(0x14040001u, instruction_at(code, 3));  // b target
    }

    TEST(AArch64Assembler, RelocatesNearValuePoolLoad)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();
        assembler.ldr(XRegister(5), Value::True());

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));

        int64_t displacement =
            allocation.code.execute_address().displacement_to(
                allocation.constant_pool_address());
        uint32_t expected =
            0x58000005 |
            ((static_cast<uint32_t>(displacement >> 2) & 0x7ffff) << 5);
        EXPECT_EQ(expected,
                  instruction_at(allocation.writable_code().data(), 0));
        EXPECT_EQ(Value::True(), reinterpret_cast<Value *>(
                                     allocation.constant_pool().data())[0]);
    }

    TEST(AArch64Assembler, RelocatesFarValuePoolLoad)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::FarPageRelative);
        AArch64Emitter &emitter = assembler.emitter();
        assembler.ldr(XRegister(5), Value::None());

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));

        EXPECT_EQ(0xf0000065,
                  instruction_at(allocation.writable_code().data(), 0));
        EXPECT_EQ(0xf947fca5,
                  instruction_at(allocation.writable_code().data(), 1));
    }

    TEST(AArch64Assembler, AdrUsesFinalLabelAfterBranchRelaxation)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler a(AArch64ValuePoolMode::FarPageRelative);
        Label resume = a.emitter().make_label();
        Label success = a.emitter().make_label();
        a.emitter().resolve(resume);
        a.cmp(XRegister(0), 3);
        a.b(AArch64Condition::NotEqual, success);
        a.adr(XRegister(22), resume);
        a.emitter().resolve(success);
        a.emit_ret();
        auto allocation = take_allocation(a.emitter().finalize(*fixture.cache));
        EXPECT_EQ(0x10ffffd6u, instruction_at(allocation.writable_code().data(),
                                              2));  // adr x22, -8
    }

    TEST(AArch64Assembler, RelocatesNearConstantPoolAddress)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();
        std::byte data[] = {std::byte{0x11}};
        ConstantPoolEntry entry = emitter.add_data_to_constant_pool(data);
        assembler.adr(XRegister(5), entry);

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));

        int64_t displacement =
            allocation.code.execute_address().displacement_to(
                allocation.constant_pool_address());
        uint32_t immediate = static_cast<uint32_t>(displacement) & 0x1fffff;
        uint32_t expected =
            0x10000005 | ((immediate & 3) << 29) | ((immediate >> 2) << 5);
        EXPECT_EQ(expected,
                  instruction_at(allocation.writable_code().data(), 0));
    }

    TEST(AArch64Assembler, RelocatesFarConstantPoolAddress)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::FarPageRelative);
        AArch64Emitter &emitter = assembler.emitter();
        std::byte data[] = {std::byte{0x11}};
        ConstantPoolEntry entry = emitter.add_data_to_constant_pool(data);
        assembler.adr(XRegister(5), entry);

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));

        uint32_t expected[2] = {};
        AArch64BufferAssembler expected_assembler(expected);
        MachineAddress instruction_pc = allocation.code.execute_address();
        MachineAddress target = allocation.constant_pool_address();
        expected_assembler.emit_adrp_page_immediate_21(
            XRegister(5), instruction_pc.aligned_displacement_to(target, 12));
        expected_assembler.emit_arithmetic_imm12(
            ArithmeticOp::Add, XRegister(5), XRegister(5),
            static_cast<uint16_t>(target.offset_within(12)));
        EXPECT_EQ(expected[0],
                  instruction_at(allocation.writable_code().data(), 0));
        EXPECT_EQ(expected[1],
                  instruction_at(allocation.writable_code().data(), 1));
    }

    TEST(AArch64Assembler, RelocationsAddToEncodedImmediates)
    {
        AArch64MacroAssembler owner(AArch64ValuePoolMode::NearLiteral);
        ConstantPoolEntry target_entry =
            owner.emitter().add_value_to_constant_pool(Value::None());

        uint32_t instruction = 0;
        MachineAddress pc =
            cl::detail::MachineAddressAccess::from_bits(0x00001000);
        MachineAddress target =
            cl::detail::MachineAddressAccess::from_bits(0x00001100);

        AArch64BufferAssembler(&instruction)
            .emit_ldr_literal_immediate_19(XRegister(5), 8);
        AArch64Relocation(target_entry,
                          AArch64RelocationKind::PcRelative19Scaled4)
            .apply(&instruction, pc, target);
        EXPECT_EQ(0x58000845, instruction);

        AArch64BufferAssembler(&instruction)
            .emit_adr_immediate_21(XRegister(5), 8);
        AArch64Relocation(target_entry, AArch64RelocationKind::PcRelative21)
            .apply(&instruction, pc, target);
        EXPECT_EQ(0x10000845, instruction);

        AArch64BufferAssembler(&instruction)
            .emit_adrp_page_immediate_21(XRegister(5), -4096);
        target = cl::detail::MachineAddressAccess::from_bits(0x00003000);
        AArch64Relocation(target_entry, AArch64RelocationKind::PageRelative21)
            .apply(&instruction, pc, target);
        EXPECT_EQ(0xb0000005, instruction);

        AArch64BufferAssembler(&instruction)
            .emit_arithmetic_imm12(ArithmeticOp::Add, XRegister(5),
                                   XRegister(5), 24);
        target = cl::detail::MachineAddressAccess::from_bits(0x00002100);
        AArch64Relocation(target_entry, AArch64RelocationKind::PageOffset12)
            .apply(&instruction, pc, target);
        EXPECT_EQ(0x910460a5, instruction);

        AArch64BufferAssembler(&instruction)
            .emit_load_store_unsigned_offset(LoadStoreOp::Load, XRegister(5),
                                             XRegister(5), 24);
        target = cl::detail::MachineAddressAccess::from_bits(0x00002100);
        AArch64Relocation(target_entry,
                          AArch64RelocationKind::PageOffset12Scaled8)
            .apply(&instruction, pc, target);
        EXPECT_EQ(0xf9408ca5, instruction);
    }

    TEST(AArch64Assembler, SelectsDirectAndSynthesizedBranches)
    {
        CacheAndPlatform fixture(16);
        AArch64MacroAssembler assembler(AArch64ValuePoolMode::NearLiteral);
        AArch64Emitter &emitter = assembler.emitter();
        assembler.b(cl::detail::MachineAddressAccess::from_bits(0x10000010));
        assembler.bl(
            cl::detail::MachineAddressAccess::from_bits(0x1234000000005678));

        CodeAllocation allocation =
            take_allocation(emitter.finalize(*fixture.cache));
        const void *code = allocation.writable_code().data();
        EXPECT_EQ(0x14000004, instruction_at(code, 0));
        EXPECT_EQ(0xd28acf10, instruction_at(code, 1));
        EXPECT_EQ(0xf2a00010, instruction_at(code, 2));
        EXPECT_EQ(0xf2c00010, instruction_at(code, 3));
        EXPECT_EQ(0xf2e24690, instruction_at(code, 4));
        EXPECT_EQ(0xd63f0200, instruction_at(code, 5));
    }

    TEST(AArch64Assembler, PageAddressUsesArchitecturalPageOfInstruction)
    {
        using cl::detail::MachineAddressAccess;
        constexpr int64_t Base = 0x1234000200000000;
        constexpr int64_t Limit = int64_t{1} << 32;
        const MachineAddress source =
            MachineAddressAccess::from_bits(Base + 4092);
        struct PageCase
        {
            int64_t offset;
            uint32_t instruction;
        };
        // Byte distances differ from the displacement between page bases.
        constexpr PageCase cases[] = {{-Limit, 0x90800005u},
                                      {4096, 0xb0000005u},
                                      {-1, 0xf0ffffe5u},
                                      {Limit - 1, 0xf07fffe5u}};
        for(const auto &[offset, instruction]: cases)
        {
            SCOPED_TRACE(offset);
            auto target = MachineAddressAccess::from_bits(Base + offset);
            auto page = AArch64Relaxation::page_address(XRegister(5), target);
            ASSERT_EQ(4u, page.select(source, target));
            uint32_t word;
            page.encode(&word, source, target);
            EXPECT_EQ(instruction, word);
        }

        for(int64_t offset: {-Limit - 1, Limit + 123})
        {
            SCOPED_TRACE(offset);
            auto target = MachineAddressAccess::from_bits(Base + offset);
            auto page = AArch64Relaxation::page_address(XRegister(5), target);
            ASSERT_EQ(16u, page.select(source, target));
            std::array<uint32_t, 4> code{};
            page.encode(code.data(), source, target);
            uintptr_t address = target.bits() & ~uintptr_t{4095};
            for(unsigned i = 0; i < 4; ++i)
            {
                const uint32_t opcode = i == 0 ? 0xd2800005u : 0xf2800005u;
                const uint32_t part = (address >> (16 * i)) & 0xffffu;
                EXPECT_EQ(opcode | (i << 21) | (part << 5), code[i]);
            }
        }
    }

    TEST(AArch64Assembler, SelectsCallEncodingAtDisplacementLimits)
    {
        constexpr uintptr_t Base = 0x10000000;
        constexpr int64_t Limit = 128 * 1024 * 1024;
        const MachineAddress source =
            cl::detail::MachineAddressAccess::from_bits(Base);
        struct CallCase
        {
            int64_t displacement;
            uint32_t size;
        };
        constexpr CallCase cases[] = {
            {-Limit - 4, 20}, {-Limit, 4}, {Limit - 4, 4}, {Limit, 20}};

        for(const auto &call_case: cases)
        {
            SCOPED_TRACE(call_case.displacement);
            const uintptr_t target_bits = static_cast<uintptr_t>(
                static_cast<int64_t>(Base) + call_case.displacement);
            const MachineAddress target =
                cl::detail::MachineAddressAccess::from_bits(target_bits);
            auto call = AArch64Relaxation::call(target, XRegister(16));
            ASSERT_EQ(call_case.size, call.select(source, target));

            std::array<uint32_t, 5> code{};
            call.encode(code.data(), source, target);
            if(call_case.size == 4)
            {
                const uint32_t immediate =
                    static_cast<uint32_t>(call_case.displacement / 4) &
                    0x03ffffffu;
                EXPECT_EQ(0x94000000u | immediate, code[0]);
            }
            else
            {
                for(uint32_t i = 0; i < 4; ++i)
                {
                    const uint32_t opcode = i == 0 ? 0xd2800010u : 0xf2800010u;
                    const uint32_t immediate = static_cast<uint32_t>(
                        (uint64_t{target_bits} >> (i * 16)) & 0xffffu);
                    EXPECT_EQ(opcode | (i << 21) | (immediate << 5), code[i]);
                }
                EXPECT_EQ(0xd63f0200u, code[4]);
            }
        }
    }

}  // namespace cl::jit
