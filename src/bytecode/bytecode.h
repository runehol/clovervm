#ifndef CL_BYTECODE_H
#define CL_BYTECODE_H

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>

namespace cl
{

    inline constexpr int32_t n_fastpath_ldar_star = 16;

    enum class RuntimeIntrinsic0 : uint8_t
    {
        Globals,
        Locals,
        ImportStar,
    };

    enum class BytecodeOperandKind : uint8_t
    {
        Register,
        Constant,
        Smi8,
        Count,
        ArgumentCount,
        KeywordCount,
        ImportLevel,
        RelativeJumpI16,
        SlotCountU16,
        AttributeReadCache,
        AttributeMutationCache,
        ModuleGlobalReadCache,
        ModuleGlobalMutationCache,
        FunctionCallCache,
        KeywordCallCache,
        ExpandedCallCache,
        OperatorCache,
        NativeTarget,
        RuntimeIntrinsic,
    };

    constexpr bool is_cache_operand(BytecodeOperandKind kind)
    {
        switch(kind)
        {
            case BytecodeOperandKind::AttributeReadCache:
            case BytecodeOperandKind::AttributeMutationCache:
            case BytecodeOperandKind::ModuleGlobalReadCache:
            case BytecodeOperandKind::ModuleGlobalMutationCache:
            case BytecodeOperandKind::FunctionCallCache:
            case BytecodeOperandKind::KeywordCallCache:
            case BytecodeOperandKind::ExpandedCallCache:
            case BytecodeOperandKind::OperatorCache:
                return true;
            default:
                return false;
        }
    }

    enum class BytecodeFormat : uint8_t
    {
        NoOperands,
        SlotCountU16,
        Constant,
        Smi8,
        Register,
        RegisterSmi8,
        RegisterRegister,
        ConstantRegister,
        ConstantRegisterRegister,
        RegisterRegisterConstantRegister,
        RegisterCount,
        ConstantModuleGlobalReadCache,
        ConstantModuleGlobalReadCacheRegister,
        ConstantModuleGlobalMutationCache,
        RegisterConstantAttributeReadCache,
        RegisterConstantAttributeMutationCache,
        OperatorCacheWithContinuation,
        OperatorCacheContinuationRelativeJump,
        RegisterOperatorCache,
        RegisterOperatorCacheWithContinuation,
        RegisterRegisterOperatorCache,
        RegisterRegisterOperatorCacheWithContinuation,
        SpecialMethodCall,
        Smi8OperatorCache,
        Smi8OperatorCacheWithContinuation,
        OperatorCache,
        ThreeRegisters,
        FourRegisters,
        FiveRegisters,
        SixRegisters,
        PositionalCall,
        KeywordCall,
        MethodPositionalPairCall,
        MethodKeywordPairCall,
        ExpandedCall,
        MethodLoad,
        NativeTarget,
        RuntimeIntrinsic,
        CodeObjectCall,
        ImportName,
        RegisterRelativeJump,
        RelativeJump,
        Smi8RelativeJump,
        Invalid,
    };

    enum class BytecodeControlFlow : uint8_t
    {
        Sequential,
        UnconditionalJump,
        ConditionalJump,
        Terminator,
        Invalid,
    };

    enum class BytecodeCompoundRole : uint8_t
    {
        None,
        BinaryOperator,
        TernaryOperator,
        BinaryOperatorContinuation,
        TernaryOperatorContinuation,
        Truthiness,
        TruthinessContinuation,
        ConditionalTruthiness,
        ConditionalTruthinessContinuation,
        MethodLoad,
        MethodLoadContinuation,
    };

    enum class Bytecode : uint8_t
    {
#define CL_BYTECODE(name, format, control_flow, compound_role) name,
#include "bytecode/bytecode.def"
#undef CL_BYTECODE
    };

    static constexpr size_t BytecodeTableSize = size_t(Bytecode::Invalid) + 1;
    static constexpr size_t BytecodeOperandLimit = 8;

    struct BytecodeFormatInfo
    {
        std::array<BytecodeOperandKind, BytecodeOperandLimit> operands{};
        uint8_t operand_count = 0;
        uint8_t byte_length = 0;
        bool valid = false;
        uint8_t continuation_offset = 0;

        constexpr uint8_t operand_width(size_t idx) const
        {
            assert(idx < operand_count);
            return operands[idx] == BytecodeOperandKind::RelativeJumpI16 ||
                           operands[idx] == BytecodeOperandKind::SlotCountU16
                       ? 2
                       : 1;
        }

        constexpr uint8_t operand_offset(size_t idx) const
        {
            assert(idx < operand_count);
            uint8_t offset = 1;
            for(size_t operand_idx = 0; operand_idx < idx; ++operand_idx)
            {
                offset += operand_width(operand_idx);
            }
            if(continuation_offset != 0 && offset >= continuation_offset)
                ++offset;
            return offset;
        }

        constexpr uint8_t length() const { return byte_length; }

        constexpr int8_t cache_operand_index() const
        {
            for(size_t idx = 0; idx < operand_count; ++idx)
            {
                if(is_cache_operand(operands[idx]))
                    return int8_t(idx);
            }
            return -1;
        }

        constexpr int8_t relative_jump_operand_index() const
        {
            for(size_t idx = 0; idx < operand_count; ++idx)
            {
                if(operands[idx] == BytecodeOperandKind::RelativeJumpI16)
                {
                    return int8_t(idx);
                }
            }
            return -1;
        }

        constexpr int8_t relative_jump_operand_offset() const
        {
            int8_t idx = relative_jump_operand_index();
            return idx < 0 ? -1 : int8_t(operand_offset(size_t(idx)));
        }
    };

    template <typename... Operands>
    constexpr BytecodeFormatInfo make_bytecode_format_info(Operands... operands)
    {
        static_assert(sizeof...(operands) <= BytecodeOperandLimit);
        BytecodeFormatInfo info = {
            {{operands...}}, uint8_t(sizeof...(operands)), 1, true};
        for(size_t idx = 0; idx < info.operand_count; ++idx)
        {
            info.byte_length += info.operand_width(idx);
        }
        return info;
    }

    constexpr BytecodeFormatInfo bytecode_format_info(BytecodeFormat format)
    {
        using Operand = BytecodeOperandKind;
        switch(format)
        {
            case BytecodeFormat::NoOperands:
                return make_bytecode_format_info();
            case BytecodeFormat::SlotCountU16:
                return make_bytecode_format_info(Operand::SlotCountU16);
            case BytecodeFormat::Constant:
                return make_bytecode_format_info(Operand::Constant);
            case BytecodeFormat::Smi8:
                return make_bytecode_format_info(Operand::Smi8);
            case BytecodeFormat::Register:
                return make_bytecode_format_info(Operand::Register);
            case BytecodeFormat::RegisterSmi8:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::Smi8);
            case BytecodeFormat::RegisterRegister:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::Register);
            case BytecodeFormat::RegisterRegisterConstantRegister:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Constant,
                    Operand::Register);
            case BytecodeFormat::ConstantRegister:
                return make_bytecode_format_info(Operand::Constant,
                                                 Operand::Register);
            case BytecodeFormat::ConstantRegisterRegister:
                return make_bytecode_format_info(
                    Operand::Constant, Operand::Register, Operand::Register);
            case BytecodeFormat::RegisterCount:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::Count);
            case BytecodeFormat::ConstantModuleGlobalReadCache:
                return make_bytecode_format_info(
                    Operand::Constant, Operand::ModuleGlobalReadCache);
            case BytecodeFormat::ConstantModuleGlobalReadCacheRegister:
                return make_bytecode_format_info(Operand::Constant,
                                                 Operand::ModuleGlobalReadCache,
                                                 Operand::Register);
            case BytecodeFormat::ConstantModuleGlobalMutationCache:
                return make_bytecode_format_info(
                    Operand::Constant, Operand::ModuleGlobalMutationCache);
            case BytecodeFormat::RegisterConstantAttributeReadCache:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::Constant,
                                                 Operand::AttributeReadCache);
            case BytecodeFormat::MethodLoad:
                {
                    BytecodeFormatInfo info = make_bytecode_format_info(
                        Operand::Register, Operand::Constant,
                        Operand::AttributeReadCache, Operand::Register);
                    info.continuation_offset = info.operand_offset(3);
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::RegisterConstantAttributeMutationCache:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Constant,
                    Operand::AttributeMutationCache);
            case BytecodeFormat::OperatorCacheContinuationRelativeJump:
                {
                    BytecodeFormatInfo info = make_bytecode_format_info(
                        Operand::OperatorCache, Operand::RelativeJumpI16);
                    info.continuation_offset = 2;
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::OperatorCacheWithContinuation:
                {
                    BytecodeFormatInfo info =
                        make_bytecode_format_info(Operand::OperatorCache);
                    info.continuation_offset = info.byte_length;
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::RegisterOperatorCache:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::OperatorCache);
            case BytecodeFormat::RegisterOperatorCacheWithContinuation:
                {
                    BytecodeFormatInfo info = make_bytecode_format_info(
                        Operand::Register, Operand::OperatorCache);
                    info.continuation_offset = info.byte_length;
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::RegisterRegisterOperatorCache:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::Register,
                                                 Operand::OperatorCache);
            case BytecodeFormat::RegisterRegisterOperatorCacheWithContinuation:
                {
                    BytecodeFormatInfo info = make_bytecode_format_info(
                        Operand::Register, Operand::Register,
                        Operand::OperatorCache);
                    info.continuation_offset = info.byte_length;
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::SpecialMethodCall:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Constant,
                    Operand::OperatorCache, Operand::Constant,
                    Operand::Constant);
            case BytecodeFormat::Smi8OperatorCache:
                return make_bytecode_format_info(Operand::Smi8,
                                                 Operand::OperatorCache);
            case BytecodeFormat::Smi8OperatorCacheWithContinuation:
                {
                    BytecodeFormatInfo info = make_bytecode_format_info(
                        Operand::Smi8, Operand::OperatorCache);
                    info.continuation_offset = info.byte_length;
                    ++info.byte_length;
                    return info;
                }
            case BytecodeFormat::OperatorCache:
                return make_bytecode_format_info(Operand::OperatorCache);
            case BytecodeFormat::ThreeRegisters:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Register);
            case BytecodeFormat::FourRegisters:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Register,
                    Operand::Register);
            case BytecodeFormat::FiveRegisters:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Register,
                    Operand::Register, Operand::Register);
            case BytecodeFormat::SixRegisters:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Register,
                    Operand::Register, Operand::Register, Operand::Register);
            case BytecodeFormat::PositionalCall:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register,
                    Operand::ArgumentCount, Operand::FunctionCallCache);
            case BytecodeFormat::ExpandedCall:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register, Operand::Register,
                    Operand::ExpandedCallCache);
            case BytecodeFormat::KeywordCall:
                return make_bytecode_format_info(
                    Operand::Register, Operand::Register,
                    Operand::ArgumentCount, Operand::Register,
                    Operand::KeywordCount, Operand::Constant,
                    Operand::KeywordCallCache);
            case BytecodeFormat::MethodPositionalPairCall:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::ArgumentCount,
                                                 Operand::FunctionCallCache);
            case BytecodeFormat::MethodKeywordPairCall:
                return make_bytecode_format_info(
                    Operand::Register, Operand::ArgumentCount,
                    Operand::Register, Operand::KeywordCount, Operand::Constant,
                    Operand::KeywordCallCache);
            case BytecodeFormat::NativeTarget:
                return make_bytecode_format_info(Operand::NativeTarget);
            case BytecodeFormat::RuntimeIntrinsic:
                return make_bytecode_format_info(Operand::RuntimeIntrinsic);
            case BytecodeFormat::CodeObjectCall:
                return make_bytecode_format_info(Operand::Constant,
                                                 Operand::Register,
                                                 Operand::ArgumentCount);
            case BytecodeFormat::ImportName:
                return make_bytecode_format_info(Operand::Constant,
                                                 Operand::ImportLevel);
            case BytecodeFormat::RegisterRelativeJump:
                return make_bytecode_format_info(Operand::Register,
                                                 Operand::RelativeJumpI16);
            case BytecodeFormat::RelativeJump:
                return make_bytecode_format_info(Operand::RelativeJumpI16);
            case BytecodeFormat::Smi8RelativeJump:
                return make_bytecode_format_info(Operand::Smi8,
                                                 Operand::RelativeJumpI16);
            case BytecodeFormat::Invalid:
                return BytecodeFormatInfo{};
        }
        return BytecodeFormatInfo{};
    }

    struct BytecodeInfo
    {
        const char *name;
        BytecodeFormat format;
        BytecodeControlFlow control_flow;
        BytecodeCompoundRole compound_role;
        // Position in the decoded operand list, independent of operand widths.
        int8_t cache_operand_index =
            bytecode_format_info(format).cache_operand_index();

        constexpr BytecodeFormatInfo format_info() const
        {
            return bytecode_format_info(format);
        }

        constexpr uint8_t length() const { return format_info().length(); }

        constexpr int8_t relative_jump_operand_offset() const
        {
            return format_info().relative_jump_operand_offset();
        }
    };

    inline constexpr std::array<BytecodeInfo, BytecodeTableSize>
        BytecodeInfoTable{{
#define CL_BYTECODE(name, format, control_flow, compound_role)                 \
    {#name, BytecodeFormat::format, BytecodeControlFlow::control_flow,         \
     BytecodeCompoundRole::compound_role},
#include "bytecode/bytecode.def"
#undef CL_BYTECODE
        }};

    static_assert(
        [] {
            for(const BytecodeInfo &info: BytecodeInfoTable)
            {
                const auto format = info.format_info();
                for(size_t idx = 0; idx < format.operand_count; ++idx)
                {
                    if(is_cache_operand(format.operands[idx]) &&
                       info.cache_operand_index != int8_t(idx))
                        return false;
                }
            }
            return true;
        }(),
        "An instruction can have at most one inline-cache operand");

    constexpr const BytecodeInfo &bytecode_info(Bytecode bytecode)
    {
        return BytecodeInfoTable[size_t(bytecode)];
    }

    constexpr Bytecode conditional_jump_continuation(Bytecode opcode)
    {
        assert(bytecode_info(opcode).compound_role ==
               BytecodeCompoundRole::ConditionalTruthiness);
        return opcode == Bytecode::JumpIfTrue ||
                       opcode == Bytecode::LoopJumpIfTrue
                   ? Bytecode::FinishJumpIfTrue
                   : Bytecode::FinishJumpIfFalse;
    }

    constexpr uint8_t bytecode_length(Bytecode bytecode)
    {
        return bytecode_info(bytecode).length();
    }

    constexpr bool is_valid_bytecode(Bytecode bytecode)
    {
        return size_t(bytecode) < size_t(Bytecode::Invalid);
    }

    inline const char *bytecode_name(Bytecode bytecode)
    {
        size_t idx = size_t(bytecode);
        return idx < BytecodeInfoTable.size() ? BytecodeInfoTable[idx].name
                                              : "<unknown>";
    }

    // Arithmetic opcode pairs share handlers; the low bit selects dispatch.
    static_assert([] {
        struct Pair
        {
            Bytecode ordinary;
            Bytecode augmented;
        };
        constexpr Pair pairs[] = {
            {Bytecode::Add, Bytecode::InPlaceAdd},
            {Bytecode::Sub, Bytecode::InPlaceSub},
            {Bytecode::Mul, Bytecode::InPlaceMul},
            {Bytecode::MatMul, Bytecode::InPlaceMatMul},
            {Bytecode::TrueDiv, Bytecode::InPlaceTrueDiv},
            {Bytecode::FloorDiv, Bytecode::InPlaceFloorDiv},
            {Bytecode::BinaryPow, Bytecode::InPlaceBinaryPow},
            {Bytecode::LShift, Bytecode::InPlaceLShift},
            {Bytecode::RShift, Bytecode::InPlaceRShift},
            {Bytecode::Mod, Bytecode::InPlaceMod},
            {Bytecode::Or, Bytecode::InPlaceOr},
            {Bytecode::And, Bytecode::InPlaceAnd},
            {Bytecode::Xor, Bytecode::InPlaceXor},
            {Bytecode::AddSmi, Bytecode::InPlaceAddSmi},
            {Bytecode::SubSmi, Bytecode::InPlaceSubSmi},
            {Bytecode::MulSmi, Bytecode::InPlaceMulSmi},
            {Bytecode::FloorDivSmi, Bytecode::InPlaceFloorDivSmi},
            {Bytecode::BinaryPowSmi, Bytecode::InPlaceBinaryPowSmi},
            {Bytecode::LShiftSmi, Bytecode::InPlaceLShiftSmi},
            {Bytecode::RShiftSmi, Bytecode::InPlaceRShiftSmi},
            {Bytecode::ModSmi, Bytecode::InPlaceModSmi},
            {Bytecode::OrSmi, Bytecode::InPlaceOrSmi},
            {Bytecode::AndSmi, Bytecode::InPlaceAndSmi},
            {Bytecode::XorSmi, Bytecode::InPlaceXorSmi},
        };
        for(Pair pair: pairs)
        {
            if((uint8_t(pair.ordinary) & 1) != 0 ||
               uint8_t(pair.augmented) != uint8_t(pair.ordinary) + 1 ||
               bytecode_info(pair.ordinary).format !=
                   bytecode_info(pair.augmented).format ||
               bytecode_info(pair.ordinary).compound_role !=
                   bytecode_info(pair.augmented).compound_role)
                return false;
        }
        return true;
    }());

    static_assert(BytecodeTableSize <= 256);
    static_assert(size_t(Bytecode::Ldar15) - size_t(Bytecode::Ldar0) + 1 ==
                  size_t(n_fastpath_ldar_star));
    static_assert(size_t(Bytecode::Star15) - size_t(Bytecode::Star0) + 1 ==
                  size_t(n_fastpath_ldar_star));
    static_assert(size_t(Bytecode::Star0) == size_t(Bytecode::Ldar15) + 1);

}  // namespace cl

#endif  // CL_BYTECODE_H
