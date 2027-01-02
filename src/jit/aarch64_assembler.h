#ifndef CL_JIT_AARCH64_ASSEMBLER_H
#define CL_JIT_AARCH64_ASSEMBLER_H

#include "jit/machine_code_emitter.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>

namespace cl::jit
{
    class TransitionInstruction;

    enum class GPRWidth : uint8_t
    {
        Bits32 = 32,
        Bits64 = 64,
    };

    template <GPRWidth Width> class GPRRegister
    {
    public:
        static constexpr GPRWidth width = Width;

        explicit constexpr GPRRegister(uint32_t register_number)
            : register_number_(register_number)
        {
            assert(register_number < 31);
        }

        constexpr uint32_t encoding() const { return register_number_; }

    private:
        uint32_t register_number_;
    };

    template <GPRWidth Width> struct GPRSP
    {
        static constexpr GPRWidth width = Width;
    };
    template <GPRWidth Width> struct GPRZero
    {
        static constexpr GPRWidth width = Width;
    };

    template <GPRWidth Width> class GPRRegisterOrSP
    {
    public:
        static constexpr GPRWidth width = Width;

        constexpr GPRRegisterOrSP(GPRRegister<Width> reg)
            : register_number_(reg.encoding())
        {
        }
        constexpr GPRRegisterOrSP(GPRSP<Width>) : register_number_(31) {}

        constexpr uint32_t encoding() const { return register_number_; }

    private:
        uint32_t register_number_;
    };

    template <GPRWidth Width> class GPRRegisterOrZero
    {
    public:
        static constexpr GPRWidth width = Width;

        constexpr GPRRegisterOrZero(GPRRegister<Width> reg)
            : register_number_(reg.encoding())
        {
        }
        constexpr GPRRegisterOrZero(GPRZero<Width>) : register_number_(31) {}

        constexpr uint32_t encoding() const { return register_number_; }

    private:
        uint32_t register_number_;
    };

    template <GPRWidth Width> class GPRAddSubImmediateDestination
    {
    public:
        static constexpr GPRWidth width = Width;

        constexpr GPRAddSubImmediateDestination(GPRRegister<Width> reg)
            : register_number_(reg.encoding()), zero_(false)
        {
        }
        constexpr GPRAddSubImmediateDestination(GPRSP<Width>)
            : register_number_(31), zero_(false)
        {
        }
        constexpr GPRAddSubImmediateDestination(GPRZero<Width>)
            : register_number_(31), zero_(true)
        {
        }

        constexpr uint32_t encoding() const { return register_number_; }
        constexpr bool is_zero() const { return zero_; }

    private:
        uint32_t register_number_;
        bool zero_;
    };

    using XRegister = GPRRegister<GPRWidth::Bits64>;
    using WRegister = GPRRegister<GPRWidth::Bits32>;
    using XSP = GPRSP<GPRWidth::Bits64>;
    using WSP = GPRSP<GPRWidth::Bits32>;
    using XZero = GPRZero<GPRWidth::Bits64>;
    using WZero = GPRZero<GPRWidth::Bits32>;
    using XRegisterOrSP = GPRRegisterOrSP<GPRWidth::Bits64>;
    using WRegisterOrSP = GPRRegisterOrSP<GPRWidth::Bits32>;
    using XRegisterOrZero = GPRRegisterOrZero<GPRWidth::Bits64>;
    using WRegisterOrZero = GPRRegisterOrZero<GPRWidth::Bits32>;

    inline constexpr XSP xsp;
    inline constexpr WSP wsp;
    inline constexpr XZero xzr;
    inline constexpr WZero wzr;

    enum class SIMDElementWidth : uint16_t
    {
        Bits8 = 8,
        Bits16 = 16,
        Bits32 = 32,
        Bits64 = 64,
    };

    enum class SIMDRegisterWidth : uint16_t
    {
        Bits64 = 64,
        Bits128 = 128,
    };

    template <SIMDElementWidth ElementWidth> class SIMDScalarRegister
    {
    public:
        explicit constexpr SIMDScalarRegister(uint32_t register_number)
            : register_number_(register_number)
        {
            assert(register_number < 32);
        }

        constexpr uint32_t encoding() const { return register_number_; }

    private:
        uint32_t register_number_;
    };

    template <SIMDRegisterWidth RegisterWidth, SIMDElementWidth ElementWidth>
    class SIMDVectorRegister
    {
        static_assert(static_cast<uint16_t>(RegisterWidth) %
                              static_cast<uint16_t>(ElementWidth) ==
                          0,
                      "SIMD vector element width does not divide its register "
                      "width");

    public:
        explicit constexpr SIMDVectorRegister(uint32_t register_number)
            : register_number_(register_number)
        {
            assert(register_number < 32);
        }

        constexpr uint32_t encoding() const { return register_number_; }

    private:
        uint32_t register_number_;
    };

    using BRegister = SIMDScalarRegister<SIMDElementWidth::Bits8>;
    using HRegister = SIMDScalarRegister<SIMDElementWidth::Bits16>;
    using SRegister = SIMDScalarRegister<SIMDElementWidth::Bits32>;
    using DRegister = SIMDScalarRegister<SIMDElementWidth::Bits64>;

    // Keep future instruction families aligned with the architectural encoding
    // patterns documented here:
    // https://developer.arm.com/documentation/ddi0602/2026-06/Index-by-Encoding
    // Prefer one method per encoding class, with typed enums containing their
    // field bits in place, over one method per instruction mnemonic.
    enum class ArithmeticOp : uint32_t
    {
        Add = 0u << 29,
        Adds = 1u << 29,
        Sub = 2u << 29,
        Subs = 3u << 29,
    };

    enum class FPBinaryOp : uint32_t
    {
        Mul = 0u << 12,
        Div = 1u << 12,
        Add = 2u << 12,
        Sub = 3u << 12,
        Max = 4u << 12,
        Min = 5u << 12,
        MaxNumber = 6u << 12,
        MinNumber = 7u << 12,
        NegatedMul = 8u << 12,
    };

    enum class FPUnaryOp : uint32_t
    {
        Mov = 0u << 15,
        Abs = 1u << 15,
        Neg = 2u << 15,
        Sqrt = 3u << 15,
        RoundNearestEven = 8u << 15,
        RoundPlusInfinity = 9u << 15,
        RoundMinusInfinity = 10u << 15,
        RoundTowardZero = 11u << 15,
        RoundNearestAway = 12u << 15,
        RoundCurrentExact = 14u << 15,
        RoundCurrent = 15u << 15,
    };

    enum class FPCompareMode : uint32_t
    {
        Quiet = 0,
        Signaling = 1u << 4,
    };

    enum class LogicalOp : uint32_t
    {
        And = 0u << 29,
        Orr = 1u << 29,
        Eor = 2u << 29,
        Ands = 3u << 29,
    };

    enum class VariableShiftOp : uint32_t
    {
        Lslv = 0,
        Asrv = 2u << 10,
    };

    enum class DivideOp : uint32_t
    {
        Udiv = 0,
        Sdiv = 1u << 10,
    };

    enum class MultiplyAccumulateOp : uint32_t
    {
        Madd = 0,
        Msub = 1u << 15,
    };

    enum class MultiplyHighOp : uint32_t
    {
        Smulh = 0,
        Umulh = 1u << 23,
    };

    enum class LoadStoreOp : uint32_t
    {
        Store = 0,
        Load = 1u << 22,
    };

    enum class PairMode : uint32_t
    {
        PostIndex = 1u << 23,
        Offset = 2u << 23,
        PreIndex = 3u << 23,
    };

    enum class InvertMode : uint32_t
    {
        Normal = 0,
        Invert = 1u << 21,
    };

    enum class ArithmeticShift : uint32_t
    {
        Lsl = 0u << 22,
        Lsr = 1u << 22,
        Asr = 2u << 22,
    };

    enum class LogicalShift : uint32_t
    {
        Lsl = 0u << 22,
        Lsr = 1u << 22,
        Asr = 2u << 22,
        Ror = 3u << 22,
    };

    enum class AddImmediateShift : uint32_t
    {
        None = 0,
        Twelve = 1u << 22,
    };

    enum class MoveWideOp : uint32_t
    {
        Movn = 0u << 29,
        Movz = 2u << 29,
        Movk = 3u << 29,
    };

    enum class MoveWideHalfword : uint32_t
    {
        Bits0 = 0u << 21,
        Bits16 = 1u << 21,
        Bits32 = 2u << 21,
        Bits48 = 3u << 21,
    };

    enum class AArch64Condition : uint8_t
    {
        Equal = 0,
        NotEqual = 1,
        CarrySet = 2,
        CarryClear = 3,
        Negative = 4,
        PositiveOrZero = 5,
        Overflow = 6,
        NoOverflow = 7,
        UnsignedHigher = 8,
        UnsignedLowerOrSame = 9,
        SignedGreaterOrEqual = 10,
        SignedLess = 11,
        SignedGreater = 12,
        SignedLessOrEqual = 13,
    };

    constexpr AArch64Condition invert_condition(AArch64Condition condition)
    {
        return static_cast<AArch64Condition>(static_cast<uint8_t>(condition) ^
                                             1u);
    }

    static_assert(invert_condition(AArch64Condition::Equal) ==
                  AArch64Condition::NotEqual);
    static_assert(invert_condition(AArch64Condition::CarrySet) ==
                  AArch64Condition::CarryClear);
    static_assert(invert_condition(AArch64Condition::Negative) ==
                  AArch64Condition::PositiveOrZero);
    static_assert(invert_condition(AArch64Condition::Overflow) ==
                  AArch64Condition::NoOverflow);
    static_assert(invert_condition(AArch64Condition::UnsignedHigher) ==
                  AArch64Condition::UnsignedLowerOrSame);
    static_assert(invert_condition(AArch64Condition::SignedGreaterOrEqual) ==
                  AArch64Condition::SignedLess);
    static_assert(invert_condition(AArch64Condition::SignedGreater) ==
                  AArch64Condition::SignedLessOrEqual);

    enum class AArch64ValuePoolMode : uint8_t
    {
        NearLiteral,
        FarPageRelative,
    };

    enum class AArch64RelaxationKind : uint8_t
    {
        UnconditionalBranch,
        Call,
        ConditionalBranch,
        CompareAndBranchZero,
        TestBitAndBranch,
        PageAddress,
    };

    namespace aarch64_detail
    {
        template <typename Operand>
        inline constexpr GPRWidth gpr_width = Operand::width;

        template <typename Operand>
        concept GPRRegisterOrZeroOperand = requires(Operand operand) {
            GPRRegisterOrZero<gpr_width<Operand>>(operand);
        };

        template <typename Operand>
        concept GPRAddSubImmediateDestinationOperand =
            requires(Operand operand) {
                GPRAddSubImmediateDestination<gpr_width<Operand>>(operand);
            };

        enum class LoadStoreAddressMode : uint8_t
        {
            UnsignedScaled,
            SignedUnscaled,
        };

        struct LoadStoreAddressEncoding
        {
            LoadStoreAddressMode mode;
            uint32_t bits;
        };

        constexpr uint32_t register_field(uint32_t encoding, uint8_t shift)
        {
            return encoding << shift;
        }

        template <typename Encoding>
        constexpr uint32_t encoding_bits(Encoding encoding)
        {
            return static_cast<uint32_t>(encoding);
        }

        constexpr uint64_t expand_f64_immediate(uint8_t immediate)
        {
            uint64_t sign = static_cast<uint64_t>(immediate & 0x80) << 56;
            uint64_t repeated_exponent_bit = (immediate & 0x40) == 0 ? 0 : 0xff;
            uint64_t exponent = (((immediate & 0x40) == 0 ? 1u : 0u) << 10) |
                                (repeated_exponent_bit << 2) |
                                ((immediate >> 4) & 0x3);
            uint64_t fraction = static_cast<uint64_t>(immediate & 0xf) << 48;
            return sign | (exponent << 52) | fraction;
        }

        constexpr std::optional<uint8_t> try_encode_f64_immediate(uint64_t bits)
        {
            uint8_t candidate = static_cast<uint8_t>(((bits >> 56) & 0x80) |
                                                     ((bits >> 55) & 0x40) |
                                                     ((bits >> 48) & 0x3f));
            if(expand_f64_immediate(candidate) != bits)
            {
                return std::nullopt;
            }
            return candidate;
        }

        template <GPRWidth Width> consteval uint32_t gpr_sf_bits()
        {
            if constexpr(Width == GPRWidth::Bits32)
            {
                return 0;
            }
            else
            {
                static_assert(Width == GPRWidth::Bits64);
                return 1u << 31;
            }
        }

        template <GPRWidth Width> consteval uint32_t gpr_load_store_size_bits()
        {
            if constexpr(Width == GPRWidth::Bits32)
            {
                return 2u << 30;
            }
            else
            {
                static_assert(Width == GPRWidth::Bits64);
                return 3u << 30;
            }
        }

        template <GPRWidth Width> consteval uint32_t gpr_byte_width()
        {
            static_assert(Width == GPRWidth::Bits32 ||
                          Width == GPRWidth::Bits64);
            return static_cast<uint32_t>(Width) / 8;
        }

        template <SIMDElementWidth Width>
        consteval uint32_t scalar_fp_type_bits()
        {
            static_assert(Width == SIMDElementWidth::Bits16 ||
                          Width == SIMDElementWidth::Bits32 ||
                          Width == SIMDElementWidth::Bits64);
            if constexpr(Width == SIMDElementWidth::Bits16)
            {
                return 0b11u << 22;
            }
            else if constexpr(Width == SIMDElementWidth::Bits32)
            {
                return 0b00u << 22;
            }
            else
            {
                return 0b01u << 22;
            }
        }

        template <SIMDElementWidth Width>
        consteval uint32_t simd_scalar_size_bits()
        {
            if constexpr(Width == SIMDElementWidth::Bits8)
            {
                return 0u << 30;
            }
            else if constexpr(Width == SIMDElementWidth::Bits16)
            {
                return 1u << 30;
            }
            else if constexpr(Width == SIMDElementWidth::Bits32)
            {
                return 2u << 30;
            }
            else
            {
                static_assert(Width == SIMDElementWidth::Bits64);
                return 3u << 30;
            }
        }

        template <SIMDElementWidth Width>
        consteval uint32_t simd_scalar_byte_width()
        {
            return static_cast<uint32_t>(Width) / 8;
        }

        std::optional<LoadStoreAddressEncoding>
        try_encode_load_store_address(XRegisterOrSP base, int64_t byte_offset,
                                      uint32_t access_bytes);

        LoadStoreAddressEncoding
        encode_load_store_address(XRegisterOrSP base, int64_t byte_offset,
                                  uint32_t access_bytes);

        inline bool fits_signed_scaled_displacement(int64_t displacement,
                                                    uint8_t immediate_bits,
                                                    uint8_t scale_shift)
        {
            int64_t scale = int64_t{1} << scale_shift;
            if(displacement % scale != 0)
            {
                return false;
            }
            int64_t scaled = displacement / scale;
            int64_t minimum = -(int64_t{1} << (immediate_bits - 1));
            int64_t maximum = (int64_t{1} << (immediate_bits - 1)) - 1;
            return scaled >= minimum && scaled <= maximum;
        }

        inline uint32_t signed_immediate(int64_t displacement,
                                         uint8_t immediate_bits,
                                         uint8_t scale_shift)
        {
            assert(fits_signed_scaled_displacement(displacement, immediate_bits,
                                                   scale_shift));
            uint64_t mask = (uint64_t{1} << immediate_bits) - 1;
            return static_cast<uint32_t>(
                (static_cast<uint64_t>(displacement >> scale_shift)) & mask);
        }

        inline std::optional<uint16_t>
        try_logical_immediate_64(uint64_t immediate)
        {
            if(immediate == 0 || immediate == UINT64_MAX)
            {
                return std::nullopt;
            }
            for(uint32_t element_size = 2; element_size <= 64;
                element_size *= 2)
            {
                uint64_t element_mask = element_size == 64
                                            ? UINT64_MAX
                                            : (uint64_t{1} << element_size) - 1;
                uint64_t element = immediate & element_mask;
                uint64_t replicated = 0;
                for(uint32_t offset = 0; offset < 64; offset += element_size)
                {
                    replicated |= element << offset;
                }
                if(replicated != immediate)
                {
                    continue;
                }

                for(uint32_t one_bits = 1; one_bits < element_size; ++one_bits)
                {
                    uint64_t ones = (uint64_t{1} << one_bits) - 1;
                    for(uint32_t rotation = 0; rotation < element_size;
                        ++rotation)
                    {
                        uint64_t rotated =
                            rotation == 0
                                ? ones
                                : ((ones >> rotation) |
                                   (ones << (element_size - rotation))) &
                                      element_mask;
                        if(rotated != element)
                        {
                            continue;
                        }

                        uint16_t n = element_size == 64 ? 1 : 0;
                        uint16_t imms = static_cast<uint16_t>(
                            (-(element_size * 2) | (one_bits - 1)) & 0x3f);
                        return static_cast<uint16_t>((n << 12) |
                                                     (rotation << 6) | imms);
                    }
                }
            }
            return std::nullopt;
        }

        inline uint16_t logical_immediate_64(uint64_t immediate)
        {
            std::optional<uint16_t> encoding =
                try_logical_immediate_64(immediate);
            assert(encoding.has_value());
            return *encoding;
        }
    }  // namespace aarch64_detail

    class AArch64Relaxation
    {
    public:
        static constexpr size_t MaximumUnitSize = 128 * 1024 * 1024;

        static AArch64Relaxation unconditional_branch(CodeTarget target,
                                                      XRegister scratch)
        {
            return AArch64Relaxation(target,
                                     AArch64RelaxationKind::UnconditionalBranch,
                                     static_cast<uint8_t>(scratch.encoding()));
        }

        static AArch64Relaxation call(CodeTarget target, XRegister scratch)
        {
            return AArch64Relaxation(target, AArch64RelaxationKind::Call,
                                     static_cast<uint8_t>(scratch.encoding()));
        }

        static AArch64Relaxation conditional_branch(Label target,
                                                    AArch64Condition condition)
        {
            return AArch64Relaxation(
                target, AArch64RelaxationKind::ConditionalBranch, 0, condition);
        }

        template <GPRWidth Width>
        static AArch64Relaxation
        compare_and_branch_zero(GPRRegister<Width> source,
                                AArch64Condition condition, Label target)
        {
            return AArch64Relaxation(
                target, AArch64RelaxationKind::CompareAndBranchZero,
                static_cast<uint8_t>(source.encoding()), condition, 0, Width);
        }

        static AArch64Relaxation test_bit_and_branch(XRegister source,
                                                     uint8_t bit,
                                                     AArch64Condition condition,
                                                     Label target)
        {
            assert(bit < 64);
            return AArch64Relaxation(
                target, AArch64RelaxationKind::TestBitAndBranch,
                static_cast<uint8_t>(source.encoding()), condition, bit);
        }

        static AArch64Relaxation page_address(XRegister destination,
                                              MachineAddress target)
        {
            return AArch64Relaxation(
                target, AArch64RelaxationKind::PageAddress,
                static_cast<uint8_t>(destination.encoding()));
        }

        const CodeTarget &target() const { return target_; }
        uint32_t min_size() const { return 4; }
        uint32_t max_size() const
        {
            switch(kind_)
            {
                case AArch64RelaxationKind::UnconditionalBranch:
                case AArch64RelaxationKind::Call:
                    return 20;
                case AArch64RelaxationKind::PageAddress:
                    return 16;
                case AArch64RelaxationKind::TestBitAndBranch:
                case AArch64RelaxationKind::CompareAndBranchZero:
                case AArch64RelaxationKind::ConditionalBranch:
                    return 8;
            }
            assert(false);
            return 0;
        }

        uint32_t select(MachineAddress source, MachineAddress target);
        void encode(void *write_pointer, MachineAddress source,
                    MachineAddress target) const;

    private:
        static constexpr uint8_t UnselectedMode = 0;
        static constexpr uint8_t NearMode = 1;
        static constexpr uint8_t FarMode = 2;

        AArch64Relaxation(CodeTarget target, AArch64RelaxationKind kind,
                          uint8_t register_number,
                          AArch64Condition condition = AArch64Condition::Equal,
                          uint8_t bit = 0, GPRWidth width = GPRWidth::Bits32)
            : target_(target), kind_(kind), register_number_(register_number),
              condition_(condition), bit_(bit), width_(width)
        {
        }

        CodeTarget target_;
        AArch64RelaxationKind kind_;
        uint8_t register_number_;
        AArch64Condition condition_;
        uint8_t bit_;
        GPRWidth width_;
        uint8_t mode_ = UnselectedMode;
    };

    enum class AArch64RelocationKind : uint8_t
    {
        PcRelative19Scaled4,
        PcRelative21,
        PageRelative21,
        PageOffset12,
        PageOffset12Scaled8,
    };

    class AArch64Relocation
    {
    public:
        AArch64Relocation(RelocationTarget target, AArch64RelocationKind kind)
            : target_(target), kind_(kind)
        {
        }

        RelocationTarget target() const { return target_; }
        void apply(void *write_pointer, MachineAddress instruction_pc,
                   MachineAddress target) const;

    private:
        RelocationTarget target_;
        AArch64RelocationKind kind_;
    };

    using AArch64Emitter =
        MachineCodeEmitter<AArch64Relaxation, AArch64Relocation>;

    class AArch64EmitterSink
    {
    public:
        explicit AArch64EmitterSink(size_t maximum_pool_span)
            : emitter_(maximum_pool_span)
        {
        }

        void write(uint32_t instruction)
        {
            emitter_.emit_bytes(&instruction, sizeof(instruction));
        }

        AArch64Emitter &emitter() { return emitter_; }

    private:
        AArch64Emitter emitter_;
    };

    class AArch64BufferSink
    {
    public:
        explicit AArch64BufferSink(void *output)
            : output_(static_cast<uint8_t *>(output))
        {
            assert(output != nullptr);
        }

        void write(uint32_t instruction)
        {
            std::memcpy(output_, &instruction, sizeof(instruction));
            output_ += sizeof(instruction);
        }

    private:
        uint8_t *output_;
    };

    template <typename Sink> class AArch64Assembler
    {
    public:
        explicit AArch64Assembler(size_t maximum_pool_span)
            : sink_(maximum_pool_span)
        {
        }
        explicit AArch64Assembler(void *output) : sink_(output) {}

        AArch64Emitter &emitter() { return sink_.emitter(); }

        template <
            aarch64_detail::GPRAddSubImmediateDestinationOperand Destination>
        void
        emit_arithmetic_imm12(ArithmeticOp operation, Destination destination,
                              GPRRegisterOrSP<Destination::width> source,
                              uint16_t immediate,
                              AddImmediateShift shift = AddImmediateShift::None)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<Destination>;
            GPRAddSubImmediateDestination<Width> encoded_destination(
                destination);
            assert(immediate < (1 << 12));
            if(encoded_destination.encoding() == 31)
            {
                bool sets_flags =
                    (static_cast<uint32_t>(operation) & (1u << 29)) != 0;
                (void)sets_flags;
                assert(encoded_destination.is_zero() == sets_flags);
            }
            write_instruction(
                0x11000000 | aarch64_detail::gpr_sf_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                aarch64_detail::encoding_bits(shift) |
                (static_cast<uint32_t>(immediate) << 10) |
                aarch64_detail::register_field(source.encoding(), 5) |
                encoded_destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand Destination>
        void emit_arithmetic_reg(ArithmeticOp operation,
                                 Destination destination,
                                 GPRRegisterOrZero<Destination::width> source1,
                                 GPRRegisterOrZero<Destination::width> source2,
                                 ArithmeticShift shift = ArithmeticShift::Lsl,
                                 uint8_t shift_amount = 0)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<Destination>;
            GPRRegisterOrZero<Width> encoded_destination(destination);
            assert(shift_amount < static_cast<uint8_t>(Width));
            write_instruction(
                0x0b000000 | aarch64_detail::gpr_sf_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                aarch64_detail::encoding_bits(shift) |
                aarch64_detail::register_field(source2.encoding(), 16) |
                (static_cast<uint32_t>(shift_amount) << 10) |
                aarch64_detail::register_field(source1.encoding(), 5) |
                encoded_destination.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_fp_binary(FPBinaryOp operation,
                            SIMDScalarRegister<Width> destination,
                            SIMDScalarRegister<Width> lhs,
                            SIMDScalarRegister<Width> rhs)
        {
            write_instruction(
                0x1e200800 | aarch64_detail::scalar_fp_type_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(rhs.encoding(), 16) |
                aarch64_detail::register_field(lhs.encoding(), 5) |
                destination.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_fp_unary(FPUnaryOp operation,
                           SIMDScalarRegister<Width> destination,
                           SIMDScalarRegister<Width> source)
        {
            write_instruction(
                0x1e204000 | aarch64_detail::scalar_fp_type_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(source.encoding(), 5) |
                destination.encoding());
        }

        void emit_fmov_immediate(DRegister destination, uint8_t immediate)
        {
            write_instruction(0x1e601000 |
                              (static_cast<uint32_t>(immediate) << 13) |
                              destination.encoding());
        }

        void emit_movi_64bit_mask(DRegister destination, uint8_t byte_mask)
        {
            write_instruction(
                0x2f00e400 | ((static_cast<uint32_t>(byte_mask) & 0xe0) << 11) |
                ((static_cast<uint32_t>(byte_mask) & 0x1f) << 5) |
                destination.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_fp_compare(SIMDScalarRegister<Width> lhs,
                             SIMDScalarRegister<Width> rhs,
                             FPCompareMode mode = FPCompareMode::Quiet)
        {
            write_instruction(
                0x1e202000 | aarch64_detail::scalar_fp_type_bits<Width>() |
                aarch64_detail::encoding_bits(mode) |
                aarch64_detail::register_field(rhs.encoding(), 16) |
                aarch64_detail::register_field(lhs.encoding(), 5));
        }

        template <SIMDElementWidth Width>
        void emit_fp_compare_zero(SIMDScalarRegister<Width> lhs,
                                  FPCompareMode mode = FPCompareMode::Quiet)
        {
            write_instruction(
                0x1e202008 | aarch64_detail::scalar_fp_type_bits<Width>() |
                aarch64_detail::encoding_bits(mode) |
                aarch64_detail::register_field(lhs.encoding(), 5));
        }

        template <SIMDElementWidth FPWidth,
                  aarch64_detail::GPRRegisterOrZeroOperand Source>
        void emit_signed_integer_to_fp(SIMDScalarRegister<FPWidth> destination,
                                       Source source)
        {
            static_assert(FPWidth == SIMDElementWidth::Bits32 ||
                          FPWidth == SIMDElementWidth::Bits64);
            constexpr GPRWidth IntegerWidth = aarch64_detail::gpr_width<Source>;
            GPRRegisterOrZero<IntegerWidth> encoded_source(source);
            write_instruction(
                0x1e220000 | aarch64_detail::gpr_sf_bits<IntegerWidth>() |
                aarch64_detail::scalar_fp_type_bits<FPWidth>() |
                aarch64_detail::register_field(encoded_source.encoding(), 5) |
                destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand Destination,
                  SIMDElementWidth FPWidth>
        void emit_fp_to_signed_integer_toward_zero(
            Destination destination, SIMDScalarRegister<FPWidth> source)
        {
            static_assert(FPWidth == SIMDElementWidth::Bits32 ||
                          FPWidth == SIMDElementWidth::Bits64);
            constexpr GPRWidth IntegerWidth =
                aarch64_detail::gpr_width<Destination>;
            GPRRegisterOrZero<IntegerWidth> encoded_destination(destination);
            write_instruction(
                0x1e380000 | aarch64_detail::gpr_sf_bits<IntegerWidth>() |
                aarch64_detail::scalar_fp_type_bits<FPWidth>() |
                aarch64_detail::register_field(source.encoding(), 5) |
                encoded_destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand Destination>
        void emit_logical_reg(LogicalOp operation, Destination destination,
                              GPRRegisterOrZero<Destination::width> source1,
                              GPRRegisterOrZero<Destination::width> source2,
                              InvertMode invert = InvertMode::Normal,
                              LogicalShift shift = LogicalShift::Lsl,
                              uint8_t shift_amount = 0)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<Destination>;
            GPRRegisterOrZero<Width> encoded_destination(destination);
            assert(shift_amount < static_cast<uint8_t>(Width));
            write_instruction(
                0x0a000000 | aarch64_detail::gpr_sf_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                aarch64_detail::encoding_bits(invert) |
                aarch64_detail::encoding_bits(shift) |
                aarch64_detail::register_field(source2.encoding(), 16) |
                (static_cast<uint32_t>(shift_amount) << 10) |
                aarch64_detail::register_field(source1.encoding(), 5) |
                encoded_destination.encoding());
        }

        void emit_logical_imm(LogicalOp operation, XRegisterOrZero destination,
                              XRegisterOrZero source, uint64_t immediate)
        {
            uint16_t encoding = aarch64_detail::logical_immediate_64(immediate);
            write_instruction(
                0x92000000 | aarch64_detail::encoding_bits(operation) |
                (static_cast<uint32_t>(encoding) << 10) |
                aarch64_detail::register_field(source.encoding(), 5) |
                destination.encoding());
        }

        void emit_divide(DivideOp operation, XRegisterOrZero destination,
                         XRegisterOrZero dividend, XRegisterOrZero divisor)
        {
            write_instruction(
                0x9ac00800 | aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(divisor.encoding(), 16) |
                aarch64_detail::register_field(dividend.encoding(), 5) |
                destination.encoding());
        }

        void emit_multiply_accumulate(MultiplyAccumulateOp operation,
                                      XRegisterOrZero destination,
                                      XRegisterOrZero multiplicand1,
                                      XRegisterOrZero multiplicand2,
                                      XRegisterOrZero accumulator)
        {
            write_instruction(
                0x9b000000 | aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(multiplicand2.encoding(), 16) |
                aarch64_detail::register_field(accumulator.encoding(), 10) |
                aarch64_detail::register_field(multiplicand1.encoding(), 5) |
                destination.encoding());
        }

        void emit_multiply_high(MultiplyHighOp operation,
                                XRegisterOrZero destination,
                                XRegisterOrZero multiplicand1,
                                XRegisterOrZero multiplicand2)
        {
            write_instruction(
                0x9b407c00 | aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(multiplicand2.encoding(), 16) |
                aarch64_detail::register_field(multiplicand1.encoding(), 5) |
                destination.encoding());
        }

        void emit_variable_shift(VariableShiftOp operation,
                                 XRegisterOrZero destination,
                                 XRegisterOrZero source, XRegisterOrZero count)
        {
            write_instruction(
                0x9ac02000 | aarch64_detail::encoding_bits(operation) |
                aarch64_detail::register_field(count.encoding(), 16) |
                aarch64_detail::register_field(source.encoding(), 5) |
                destination.encoding());
        }

        void emit_count_leading_sign_bits(XRegisterOrZero destination,
                                          XRegisterOrZero source)
        {
            write_instruction(
                0xdac01400 |
                aarch64_detail::register_field(source.encoding(), 5) |
                destination.encoding());
        }

        void emit_signed_bitfield_move(XRegisterOrZero destination,
                                       XRegisterOrZero source, uint8_t rotate,
                                       uint8_t source_high_bit)
        {
            assert(rotate < 64);
            assert(source_high_bit < 64);
            write_instruction(
                0x93400000 | (static_cast<uint32_t>(rotate) << 16) |
                (static_cast<uint32_t>(source_high_bit) << 10) |
                aarch64_detail::register_field(source.encoding(), 5) |
                destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand Destination>
        void emit_conditional_select(
            AArch64Condition condition, Destination destination,
            GPRRegisterOrZero<Destination::width> when_true,
            GPRRegisterOrZero<Destination::width> when_false)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<Destination>;
            GPRRegisterOrZero<Width> encoded_destination(destination);
            write_instruction(
                0x1a800000 | aarch64_detail::gpr_sf_bits<Width>() |
                aarch64_detail::register_field(when_false.encoding(), 16) |
                (static_cast<uint32_t>(condition) << 12) |
                aarch64_detail::register_field(when_true.encoding(), 5) |
                encoded_destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand Destination>
        void emit_move_wide_imm16(
            MoveWideOp operation, Destination destination, uint16_t immediate,
            MoveWideHalfword halfword = MoveWideHalfword::Bits0)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<Destination>;
            GPRRegisterOrZero<Width> encoded_destination(destination);
            if constexpr(Width == GPRWidth::Bits32)
            {
                assert(halfword == MoveWideHalfword::Bits0 ||
                       halfword == MoveWideHalfword::Bits16);
            }
            write_instruction(0x12800000 |
                              aarch64_detail::gpr_sf_bits<Width>() |
                              aarch64_detail::encoding_bits(operation) |
                              aarch64_detail::encoding_bits(halfword) |
                              (static_cast<uint32_t>(immediate) << 5) |
                              encoded_destination.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand ValueOperand>
        void emit_load_store_unsigned_offset(LoadStoreOp operation,
                                             ValueOperand value,
                                             XRegisterOrSP base,
                                             uint16_t byte_offset)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<ValueOperand>;
            GPRRegisterOrZero<Width> encoded_value(value);
            constexpr uint32_t AccessBytes =
                aarch64_detail::gpr_byte_width<Width>();
            assert(byte_offset % AccessBytes == 0);
            uint32_t scaled_offset = byte_offset / AccessBytes;
            assert(scaled_offset < (1 << 12));
            write_instruction(
                0x39000000 | aarch64_detail::gpr_load_store_size_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                (scaled_offset << 10) |
                aarch64_detail::register_field(base.encoding(), 5) |
                encoded_value.encoding());
        }

        template <aarch64_detail::GPRRegisterOrZeroOperand ValueOperand>
        void emit_load_store_unscaled(LoadStoreOp operation, ValueOperand value,
                                      XRegisterOrSP base, int16_t byte_offset)
        {
            constexpr GPRWidth Width = aarch64_detail::gpr_width<ValueOperand>;
            GPRRegisterOrZero<Width> encoded_value(value);
            uint32_t immediate =
                aarch64_detail::signed_immediate(byte_offset, 9, 0);
            write_instruction(
                0x38000000 | aarch64_detail::gpr_load_store_size_bits<Width>() |
                aarch64_detail::encoding_bits(operation) | (immediate << 12) |
                aarch64_detail::register_field(base.encoding(), 5) |
                encoded_value.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_load_store_unsigned_offset(LoadStoreOp operation,
                                             SIMDScalarRegister<Width> value,
                                             XRegisterOrSP base,
                                             uint16_t byte_offset)
        {
            constexpr uint32_t AccessBytes =
                aarch64_detail::simd_scalar_byte_width<Width>();
            assert(byte_offset % AccessBytes == 0);
            uint32_t scaled_offset = byte_offset / AccessBytes;
            assert(scaled_offset < (1u << 12));
            write_instruction(
                0x3d000000 | aarch64_detail::simd_scalar_size_bits<Width>() |
                aarch64_detail::encoding_bits(operation) |
                (scaled_offset << 10) |
                aarch64_detail::register_field(base.encoding(), 5) |
                value.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_load_store_unscaled(LoadStoreOp operation,
                                      SIMDScalarRegister<Width> value,
                                      XRegisterOrSP base, int16_t byte_offset)
        {
            uint32_t immediate =
                aarch64_detail::signed_immediate(byte_offset, 9, 0);
            write_instruction(
                0x3c000000 | aarch64_detail::simd_scalar_size_bits<Width>() |
                aarch64_detail::encoding_bits(operation) | (immediate << 12) |
                aarch64_detail::register_field(base.encoding(), 5) |
                value.encoding());
        }

        template <GPRWidth Width>
        void emit_load_store(LoadStoreOp operation, GPRRegister<Width> value,
                             XRegisterOrSP base, int64_t byte_offset)
        {
            constexpr uint32_t AccessBytes =
                aarch64_detail::gpr_byte_width<Width>();
            aarch64_detail::LoadStoreAddressEncoding address =
                aarch64_detail::encode_load_store_address(base, byte_offset,
                                                          AccessBytes);
            uint32_t instruction_base =
                address.mode ==
                        aarch64_detail::LoadStoreAddressMode::UnsignedScaled
                    ? 0x39000000
                    : 0x38000000;
            write_instruction(
                instruction_base |
                aarch64_detail::gpr_load_store_size_bits<Width>() |
                aarch64_detail::encoding_bits(operation) | address.bits |
                value.encoding());
        }

        template <SIMDElementWidth Width>
        void emit_load_store(LoadStoreOp operation,
                             SIMDScalarRegister<Width> value,
                             XRegisterOrSP base, int64_t byte_offset)
        {
            constexpr uint32_t AccessBytes =
                aarch64_detail::simd_scalar_byte_width<Width>();
            aarch64_detail::LoadStoreAddressEncoding address =
                aarch64_detail::encode_load_store_address(base, byte_offset,
                                                          AccessBytes);
            uint32_t instruction_base =
                address.mode ==
                        aarch64_detail::LoadStoreAddressMode::UnsignedScaled
                    ? 0x3d000000
                    : 0x3c000000;
            write_instruction(instruction_base |
                              aarch64_detail::simd_scalar_size_bits<Width>() |
                              aarch64_detail::encoding_bits(operation) |
                              address.bits | value.encoding());
        }

        template <typename Register>
        requires(std::is_same_v<Register, XRegister> ||
                 std::is_same_v<Register, DRegister>)
        void emit_load_store_pair(LoadStoreOp operation, Register first,
                                  Register second, XRegisterOrSP base,
                                  int32_t byte_offset,
                                  PairMode mode = PairMode::Offset)
        {
            constexpr uint32_t opcode =
                std::is_same_v<Register, XRegister> ? 0xa8000000u : 0x6c000000u;
            if constexpr(std::is_same_v<Register, XRegister>)
            {
                assert(mode == PairMode::Offset ||
                       (base.encoding() != first.encoding() &&
                        base.encoding() != second.encoding()));
            }
            assert(operation != LoadStoreOp::Load ||
                   first.encoding() != second.encoding());
            write_instruction(
                opcode | aarch64_detail::encoding_bits(mode) |
                aarch64_detail::encoding_bits(operation) |
                (aarch64_detail::signed_immediate(byte_offset, 7, 3) << 15) |
                aarch64_detail::register_field(second.encoding(), 10) |
                aarch64_detail::register_field(base.encoding(), 5) |
                first.encoding());
        }

        void emit_ldrb_unsigned_offset(WRegister destination,
                                       XRegisterOrSP base, uint16_t byte_offset)
        {
            assert(byte_offset < 4096);
            write_instruction(
                0x39400000u | (uint32_t{byte_offset} << 10) |
                aarch64_detail::register_field(base.encoding(), 5) |
                destination.encoding());
        }

        void emit_test_bit_and_branch_immediate(XRegister source, uint8_t bit,
                                                AArch64Condition condition,
                                                int32_t byte_displacement)
        {
            assert(bit < 64);
            assert(condition == AArch64Condition::Equal ||
                   condition == AArch64Condition::NotEqual);
            const uint32_t opcode = condition == AArch64Condition::Equal
                                        ? 0x36000000u
                                        : 0x37000000u;
            const uint32_t immediate =
                aarch64_detail::signed_immediate(byte_displacement, 14, 2);
            write_instruction(opcode | ((uint32_t{bit} >> 5) << 31) |
                              ((bit & 31u) << 19) | (immediate << 5) |
                              source.encoding());
        }

        template <GPRWidth Width>
        void emit_compare_and_branch_zero_immediate(GPRRegister<Width> source,
                                                    AArch64Condition condition,
                                                    int32_t byte_displacement)
        {
            assert(condition == AArch64Condition::Equal ||
                   condition == AArch64Condition::NotEqual);
            const uint32_t opcode = condition == AArch64Condition::Equal
                                        ? 0x34000000u
                                        : 0x35000000u;
            const uint32_t immediate =
                aarch64_detail::signed_immediate(byte_displacement, 19, 2);
            write_instruction(aarch64_detail::gpr_sf_bits<Width>() | opcode |
                              (immediate << 5) | source.encoding());
        }

        void emit_b_conditional_immediate(AArch64Condition condition,
                                          int32_t byte_displacement)
        {
            uint32_t immediate =
                aarch64_detail::signed_immediate(byte_displacement, 19, 2);
            write_instruction(0x54000000 | (immediate << 5) |
                              static_cast<uint32_t>(condition));
        }

        void emit_b_immediate_26(int64_t byte_displacement)
        {
            write_instruction(0x14000000 | aarch64_detail::signed_immediate(
                                               byte_displacement, 26, 2));
        }

        void emit_bl_immediate_26(int64_t byte_displacement)
        {
            write_instruction(0x94000000 | aarch64_detail::signed_immediate(
                                               byte_displacement, 26, 2));
        }

        void emit_br(XRegister target)
        {
            write_instruction(0xd61f0000 | aarch64_detail::register_field(
                                               target.encoding(), 5));
        }

        void emit_blr(XRegister target)
        {
            write_instruction(0xd63f0000 | aarch64_detail::register_field(
                                               target.encoding(), 5));
        }

        void push_frame_record()
        {
            emit_load_store_pair(LoadStoreOp::Store, XRegister(29),
                                 XRegister(30), xsp, -16, PairMode::PreIndex);
            emit_arithmetic_imm12(ArithmeticOp::Add, XRegister(29), xsp, 0);
        }

        void pop_frame_record()
        {
            emit_arithmetic_imm12(ArithmeticOp::Add, xsp, XRegister(29), 0);
            emit_load_store_pair(LoadStoreOp::Load, XRegister(29),
                                 XRegister(30), xsp, 16, PairMode::PostIndex);
        }

        void emit_ret(XRegister target = XRegister(30))
        {
            write_instruction(0xd65f0000 | aarch64_detail::register_field(
                                               target.encoding(), 5));
        }

        void emit_ldr_literal_immediate_19(XRegister destination,
                                           int64_t byte_displacement)
        {
            write_instruction(
                0x58000000 |
                (aarch64_detail::signed_immediate(byte_displacement, 19, 2)
                 << 5) |
                destination.encoding());
        }

        void emit_adr_immediate_21(XRegister destination,
                                   int64_t byte_displacement)
        {
            uint32_t immediate =
                aarch64_detail::signed_immediate(byte_displacement, 21, 0);
            uint32_t immediate_low = immediate & 3;
            uint32_t immediate_high = immediate >> 2;
            write_instruction(0x10000000 | (immediate_low << 29) |
                              (immediate_high << 5) | destination.encoding());
        }

        void emit_adrp_page_immediate_21(XRegister destination,
                                         int64_t page_displacement)
        {
            assert(page_displacement % 4096 == 0);
            uint32_t immediate =
                aarch64_detail::signed_immediate(page_displacement, 21, 12);
            uint32_t immediate_low = immediate & 3;
            uint32_t immediate_high = immediate >> 2;
            write_instruction(0x90000000 | (immediate_low << 29) |
                              (immediate_high << 5) | destination.encoding());
        }

    private:
        void write_instruction(uint32_t instruction)
        {
            sink_.write(instruction);
        }

        Sink sink_;
    };

    using AArch64EmitterAssembler = AArch64Assembler<AArch64EmitterSink>;
    using AArch64BufferAssembler = AArch64Assembler<AArch64BufferSink>;

    class AArch64MacroAssembler : public AArch64EmitterAssembler
    {
    public:
        explicit AArch64MacroAssembler(AArch64ValuePoolMode pool_mode)
            : AArch64EmitterAssembler(maximum_pool_span(pool_mode)),
              pool_mode_(pool_mode)
        {
        }

        void mov(XRegisterOrZero destination, uint64_t immediate);
        void mov(WRegisterOrZero destination, uint32_t immediate);
        void mov(XRegisterOrZero destination, XRegisterOrZero source);
        void mov(WRegisterOrZero destination, WRegisterOrZero source);
        void mvn(XRegisterOrZero destination, XRegisterOrZero source);
        void mvn(WRegisterOrZero destination, WRegisterOrZero source);
        void neg(XRegisterOrZero destination, XRegisterOrZero source);
        void neg(WRegisterOrZero destination, WRegisterOrZero source);
        void madd(XRegisterOrZero destination, XRegisterOrZero multiplicand1,
                  XRegisterOrZero multiplicand2, XRegisterOrZero accumulator);
        void mul(XRegisterOrZero destination, XRegisterOrZero multiplicand1,
                 XRegisterOrZero multiplicand2);
        void smulh(XRegisterOrZero destination, XRegisterOrZero multiplicand1,
                   XRegisterOrZero multiplicand2);
        void umulh(XRegisterOrZero destination, XRegisterOrZero multiplicand1,
                   XRegisterOrZero multiplicand2);
        void asr(XRegisterOrZero destination, XRegisterOrZero source,
                 uint8_t shift_amount);
        void cmp(XRegisterOrZero left, XRegisterOrZero right);
        void cmp(XRegister left, uint16_t immediate);
        void cmp(WRegisterOrZero left, WRegisterOrZero right);
        void cmn(XRegisterOrZero left, XRegisterOrZero right);
        void cmn(WRegisterOrZero left, WRegisterOrZero right);
        void tst(XRegisterOrZero left, XRegisterOrZero right);
        void tst(XRegisterOrZero source, uint64_t immediate);
        void ldrb(WRegister destination, XRegisterOrSP base,
                  uint16_t byte_offset = 0)
        {
            emit_ldrb_unsigned_offset(destination, base, byte_offset);
        }
        void ldr(XRegister destination, XRegisterOrSP base,
                 int64_t byte_offset);
        void ldr(WRegister destination, XRegisterOrSP base,
                 int64_t byte_offset);
        template <SIMDElementWidth Width>
        void ldr(SIMDScalarRegister<Width> destination, XRegisterOrSP base,
                 int64_t byte_offset)
        {
            emit_load_store(LoadStoreOp::Load, destination, base, byte_offset);
        }
        void ldr(XRegister destination, Value value);
        void ldr(XRegister destination, HeapObject *object);
        // The local label must be within ADR's signed 21-bit byte range.
        void adr(XRegister destination, Label target);
        void adr(XRegister destination, ConstantPoolEntry target);
        // Materialize the 4 KiB architectural page containing target.
        void load_page_address(XRegister destination, MachineAddress target);
        ConstantPoolEntry
        add_transition_program(std::span<const TransitionInstruction> program);
        void str(XRegister source, XRegisterOrSP base, int64_t byte_offset);
        template <SIMDElementWidth Width>
        void str(SIMDScalarRegister<Width> source, XRegisterOrSP base,
                 int64_t byte_offset)
        {
            emit_load_store(LoadStoreOp::Store, source, base, byte_offset);
        }

        void b(CodeTarget target, XRegister scratch = XRegister(16));
        void b(AArch64Condition condition, Label target);
        void tbz(XRegister source, uint8_t bit, Label target);
        void tbnz(XRegister source, uint8_t bit, Label target);
        template <GPRWidth Width>
        void cbz(GPRRegister<Width> source, Label target)
        {
            emitter().emit_relaxation(
                AArch64Relaxation::compare_and_branch_zero(
                    source, AArch64Condition::Equal, target));
        }

        template <GPRWidth Width>
        void cbnz(GPRRegister<Width> source, Label target)
        {
            emitter().emit_relaxation(
                AArch64Relaxation::compare_and_branch_zero(
                    source, AArch64Condition::NotEqual, target));
        }
        void bl(CodeTarget target, XRegister scratch = XRegister(16));

    private:
        void ldr(XRegister destination, ConstantPoolEntry entry);

        static constexpr size_t
        maximum_pool_span(AArch64ValuePoolMode pool_mode)
        {
            return pool_mode == AArch64ValuePoolMode::NearLiteral
                       ? 1024 * 1024
                       : AArch64Relaxation::MaximumUnitSize;
        }

        AArch64ValuePoolMode pool_mode_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_ASSEMBLER_H
