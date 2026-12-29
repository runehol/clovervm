#ifndef CL_BYTECODE_H
#define CL_BYTECODE_H

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>

namespace cl
{

    // Logical bytecode register index. Frame-relative offsets use int32_t.
    using RegisterIndex = int32_t;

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
        Smi,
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
        Smi,
        Register,
        RegisterSmi,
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
        SmiOperatorCache,
        SmiOperatorCacheWithContinuation,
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
        SmiRelativeJump,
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
#define CL_BYTECODE(name, format, control_flow, compound_role, ...) name,
#include "bytecode/bytecode.def"
#undef CL_BYTECODE
        Invalid,
        // Prefixes have dispatch slots but no standalone instruction metadata.
        Wide16 = 255,
        Wide32 = 254,
    };

    static constexpr size_t BytecodeInfoTableSize =
        size_t(Bytecode::Invalid) + 1;
    static constexpr size_t BytecodeTableSize = 256;
    static constexpr size_t BytecodeOperandLimit = 8;

    enum class OperandWidth : uint8_t
    {
        Default,
        Wide16,
        Wide32,
    };

    constexpr bool is_signed_operand(BytecodeOperandKind kind)
    {
        using K = BytecodeOperandKind;
        return kind == K::Register || kind == K::Smi ||
               kind == K::RelativeJumpI16;
    }

    constexpr bool is_scalable_operand(BytecodeOperandKind kind)
    {
        using K = BytecodeOperandKind;
        return kind != K::RelativeJumpI16 && kind != K::SlotCountU16 &&
               kind != K::RuntimeIntrinsic;
    }

    constexpr uint8_t operand_size(BytecodeOperandKind kind, OperandWidth width)
    {
        if(!is_scalable_operand(kind))
            return kind == BytecodeOperandKind::RuntimeIntrinsic ? 1 : 2;
        return uint8_t(1u << uint8_t(width));
    }

    struct BytecodeOperandInfo
    {
        BytecodeOperandKind kind;
        uint8_t offset;
        uint8_t size;

        constexpr bool is_signed() const { return is_signed_operand(kind); }

        constexpr bool fits(int64_t value) const
        {
            const int64_t limit = int64_t{1} << (8 * size - is_signed());
            return value >= (is_signed() ? -limit : 0) && value < limit;
        }
    };

    // All offsets include prefixes and are relative to the start of the bundle.
    struct BytecodeFormatInfo
    {
        std::array<BytecodeOperandInfo, BytecodeOperandLimit> operands{};
        uint8_t operand_count = 0;
        uint8_t byte_length = 0;
        uint8_t continuation_offset = 0;

        constexpr uint8_t length() const { return byte_length; }

        constexpr uint8_t entry_length() const
        {
            return continuation_offset ? continuation_offset : byte_length;
        }

        constexpr const BytecodeOperandInfo &operand(size_t idx) const
        {
            assert(idx < operand_count);
            return operands[idx];
        }

        constexpr uint8_t operand_width(size_t idx) const
        {
            return operand(idx).size;
        }

        constexpr uint8_t operand_offset(size_t idx) const
        {
            return operand(idx).offset;
        }

        constexpr bool has_scalable_operand() const
        {
            for(size_t idx = 0; idx < operand_count; ++idx)
            {
                if(is_scalable_operand(operand(idx).kind))
                    return true;
            }
            return false;
        }

        constexpr int8_t cache_operand_index() const
        {
            for(size_t idx = 0; idx < operand_count; ++idx)
            {
                if(is_cache_operand(operand(idx).kind))
                    return int8_t(idx);
            }
            return -1;
        }

        constexpr int8_t relative_jump_operand_index() const
        {
            for(size_t idx = 0; idx < operand_count; ++idx)
            {
                if(operand(idx).kind == BytecodeOperandKind::RelativeJumpI16)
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

    constexpr BytecodeFormatInfo
    make_bytecode_format_info(BytecodeFormat format, OperandWidth width)
    {
        using K = BytecodeOperandKind;
        auto entry = [width](auto... kinds) {
            static_assert(sizeof...(kinds) <= BytecodeOperandLimit);
            BytecodeFormatInfo info;
            info.byte_length = width == OperandWidth::Default ? 1 : 2;
            for(K kind: std::array<K, sizeof...(kinds)>{kinds...})
            {
                uint8_t size = operand_size(kind, width);
                info.operands[info.operand_count++] = {kind, info.byte_length,
                                                       size};
                info.byte_length += size;
            }
            return info;
        };

        auto compound = [](BytecodeFormatInfo head,
                           const BytecodeFormatInfo &tail) {
            assert(head.operand_count + tail.operand_count <=
                   BytecodeOperandLimit);
            head.continuation_offset = head.byte_length;
            for(size_t i = 0; i < tail.operand_count; ++i)
            {
                BytecodeOperandInfo field = tail.operand(i);
                field.offset += head.continuation_offset;
                head.operands[head.operand_count++] = field;
            }
            head.byte_length += tail.length();
            return head;
        };

        switch(format)
        {
            case BytecodeFormat::NoOperands:
                return entry();
            case BytecodeFormat::SlotCountU16:
                return entry(K::SlotCountU16);
            case BytecodeFormat::Constant:
                return entry(K::Constant);
            case BytecodeFormat::Smi:
                return entry(K::Smi);
            case BytecodeFormat::Register:
                return entry(K::Register);
            case BytecodeFormat::RegisterSmi:
                return entry(K::Register, K::Smi);
            case BytecodeFormat::RegisterRegister:
                return entry(K::Register, K::Register);
            case BytecodeFormat::RegisterRegisterConstantRegister:
                return entry(K::Register, K::Register, K::Constant,
                             K::Register);
            case BytecodeFormat::ConstantRegister:
                return entry(K::Constant, K::Register);
            case BytecodeFormat::ConstantRegisterRegister:
                return entry(K::Constant, K::Register, K::Register);
            case BytecodeFormat::RegisterCount:
                return entry(K::Register, K::Count);
            case BytecodeFormat::ConstantModuleGlobalReadCache:
                return entry(K::Constant, K::ModuleGlobalReadCache);
            case BytecodeFormat::ConstantModuleGlobalReadCacheRegister:
                return entry(K::Constant, K::ModuleGlobalReadCache,
                             K::Register);
            case BytecodeFormat::ConstantModuleGlobalMutationCache:
                return entry(K::Constant, K::ModuleGlobalMutationCache);
            case BytecodeFormat::RegisterConstantAttributeReadCache:
                return entry(K::Register, K::Constant, K::AttributeReadCache);
            case BytecodeFormat::MethodLoad:
                return compound(
                    entry(K::Register, K::Constant, K::AttributeReadCache),
                    entry(K::Register));
            case BytecodeFormat::RegisterConstantAttributeMutationCache:
                return entry(K::Register, K::Constant,
                             K::AttributeMutationCache);
            case BytecodeFormat::OperatorCacheContinuationRelativeJump:
                return compound(entry(K::OperatorCache),
                                entry(K::RelativeJumpI16));
            case BytecodeFormat::OperatorCacheWithContinuation:
                return compound(entry(K::OperatorCache), entry());
            case BytecodeFormat::RegisterOperatorCache:
                return entry(K::Register, K::OperatorCache);
            case BytecodeFormat::RegisterOperatorCacheWithContinuation:
                return compound(entry(K::Register, K::OperatorCache), entry());
            case BytecodeFormat::RegisterRegisterOperatorCache:
                return entry(K::Register, K::Register, K::OperatorCache);
            case BytecodeFormat::RegisterRegisterOperatorCacheWithContinuation:
                return compound(
                    entry(K::Register, K::Register, K::OperatorCache), entry());
            case BytecodeFormat::SpecialMethodCall:
                return entry(K::Register, K::Constant, K::OperatorCache,
                             K::Constant, K::Constant);
            case BytecodeFormat::SmiOperatorCache:
                return entry(K::Smi, K::OperatorCache);
            case BytecodeFormat::SmiOperatorCacheWithContinuation:
                return compound(entry(K::Smi, K::OperatorCache), entry());
            case BytecodeFormat::OperatorCache:
                return entry(K::OperatorCache);
            case BytecodeFormat::ThreeRegisters:
                return entry(K::Register, K::Register, K::Register);
            case BytecodeFormat::FourRegisters:
                return entry(K::Register, K::Register, K::Register,
                             K::Register);
            case BytecodeFormat::FiveRegisters:
                return entry(K::Register, K::Register, K::Register, K::Register,
                             K::Register);
            case BytecodeFormat::SixRegisters:
                return entry(K::Register, K::Register, K::Register, K::Register,
                             K::Register, K::Register);
            case BytecodeFormat::PositionalCall:
                return entry(K::Register, K::Register, K::ArgumentCount,
                             K::FunctionCallCache);
            case BytecodeFormat::ExpandedCall:
                return entry(K::Register, K::Register, K::Register,
                             K::ExpandedCallCache);
            case BytecodeFormat::KeywordCall:
                return entry(K::Register, K::Register, K::ArgumentCount,
                             K::Register, K::KeywordCount, K::Constant,
                             K::KeywordCallCache);
            case BytecodeFormat::MethodPositionalPairCall:
                return entry(K::Register, K::ArgumentCount,
                             K::FunctionCallCache);
            case BytecodeFormat::MethodKeywordPairCall:
                return entry(K::Register, K::ArgumentCount, K::Register,
                             K::KeywordCount, K::Constant, K::KeywordCallCache);
            case BytecodeFormat::NativeTarget:
                return entry(K::NativeTarget);
            case BytecodeFormat::RuntimeIntrinsic:
                return entry(K::RuntimeIntrinsic);
            case BytecodeFormat::CodeObjectCall:
                return entry(K::Constant, K::Register, K::ArgumentCount);
            case BytecodeFormat::ImportName:
                return entry(K::Constant, K::ImportLevel);
            case BytecodeFormat::RegisterRelativeJump:
                return entry(K::Register, K::RelativeJumpI16);
            case BytecodeFormat::RelativeJump:
                return entry(K::RelativeJumpI16);
            case BytecodeFormat::SmiRelativeJump:
                return entry(K::Smi, K::RelativeJumpI16);
            case BytecodeFormat::Invalid:
                return BytecodeFormatInfo{};
        }
        return BytecodeFormatInfo{};
    }

    // Layout is independent of whether dispatch supports a particular width.
    inline constexpr auto BytecodeFormatTable = [] {
        constexpr size_t formats = size_t(BytecodeFormat::Invalid) + 1;
        constexpr size_t widths = size_t(OperandWidth::Wide32) + 1;
        std::array<std::array<BytecodeFormatInfo, widths>, formats> table{};
        for(size_t format = 0; format < formats; ++format)
        {
            for(size_t width = 0; width < widths; ++width)
                table[format][width] = make_bytecode_format_info(
                    BytecodeFormat(format), OperandWidth(width));
        }
        return table;
    }();

    constexpr const BytecodeFormatInfo &
    bytecode_format_info(BytecodeFormat format,
                         OperandWidth width = OperandWidth::Default)
    {
        return BytecodeFormatTable[size_t(format)][size_t(width)];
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
        bool supports_wide =
            bytecode_format_info(format).has_scalable_operand();

        constexpr const BytecodeFormatInfo &
        format_info(OperandWidth width = OperandWidth::Default) const
        {
            return bytecode_format_info(format, width);
        }

        constexpr uint8_t length() const { return format_info().length(); }

        constexpr int8_t relative_jump_operand_offset() const
        {
            return format_info().relative_jump_operand_offset();
        }
    };

    constexpr Bytecode continuation_opcode(Bytecode opcode,
                                           BytecodeCompoundRole role)
    {
        switch(role)
        {
            case BytecodeCompoundRole::MethodLoad:
                return Bytecode::FinishLoadMethod;
            case BytecodeCompoundRole::ConditionalTruthiness:
                return opcode == Bytecode::JumpIfTrue ||
                               opcode == Bytecode::LoopJumpIfTrue
                           ? Bytecode::FinishJumpIfTrue
                           : Bytecode::FinishJumpIfFalse;
            case BytecodeCompoundRole::Truthiness:
                return opcode == Bytecode::ToBool
                           ? Bytecode::FinishTruthiness
                           : Bytecode::FinishTruthinessNot;
            case BytecodeCompoundRole::BinaryOperator:
                return Bytecode::CheckOperatorNotImplemented;
            case BytecodeCompoundRole::TernaryOperator:
                return Bytecode::CheckTernaryOperatorNotImplemented;
            default:
                assert(false && "Expected a compound bytecode head");
                return Bytecode::Invalid;
        }
    }

    inline constexpr auto BytecodeInfoTable = [] {
        std::array<BytecodeInfo, BytecodeInfoTableSize> table{{
#define CL_BYTECODE(name, format, control_flow, compound_role, ...)            \
    {#name, BytecodeFormat::format, BytecodeControlFlow::control_flow,         \
     BytecodeCompoundRole::compound_role},
#include "bytecode/bytecode.def"
#undef CL_BYTECODE
            {"Invalid", BytecodeFormat::Invalid, BytecodeControlFlow::Invalid,
             BytecodeCompoundRole::None},
        }};

        // A continuation inherits the width of its bundle even when it has
        // only a fixed displacement or no operands of its own.
        for(size_t i = 0; i < size_t(Bytecode::Invalid); ++i)
        {
            const BytecodeInfo &info = table[i];
            if(info.supports_wide && info.format_info().continuation_offset)
            {
                Bytecode tail =
                    continuation_opcode(Bytecode(i), info.compound_role);
                table[size_t(tail)].supports_wide = true;
            }
        }
        return table;
    }();

    static_assert(
        [] {
            for(const auto &layouts: BytecodeFormatTable)
            {
                int8_t cache_index = layouts[size_t(OperandWidth::Default)]
                                         .cache_operand_index();
                for(const BytecodeFormatInfo &layout: layouts)
                {
                    if(layout.cache_operand_index() != cache_index)
                        return false;
                    for(size_t idx = 0; idx < layout.operand_count; ++idx)
                    {
                        if(is_cache_operand(layout.operand(idx).kind) &&
                           cache_index != int8_t(idx))
                            return false;
                    }
                }
            }
            return true;
        }(),
        "An instruction has at most one cache operand at a width-independent "
        "index");

    constexpr const BytecodeInfo &bytecode_info(Bytecode bytecode)
    {
        assert(size_t(bytecode) < BytecodeInfoTable.size());
        return BytecodeInfoTable[size_t(bytecode)];
    }

    constexpr Bytecode continuation_opcode(Bytecode opcode)
    {
        return continuation_opcode(opcode, bytecode_info(opcode).compound_role);
    }

    constexpr uint8_t bytecode_length(Bytecode bytecode)
    {
        return bytecode_info(bytecode).length();
    }

    // Only base opcodes can identify an instruction.
    constexpr bool is_valid_bytecode(Bytecode bytecode)
    {
        return size_t(bytecode) < size_t(Bytecode::Invalid);
    }

    constexpr bool supports_operand_width(Bytecode opcode, OperandWidth width)
    {
        if(!is_valid_bytecode(opcode))
            return false;
        return width == OperandWidth::Default ||
               ((width == OperandWidth::Wide16 ||
                 width == OperandWidth::Wide32) &&
                bytecode_info(opcode).supports_wide);
    }

    inline const char *bytecode_name(Bytecode bytecode)
    {
        if(bytecode == Bytecode::Wide16)
            return "Wide16";
        if(bytecode == Bytecode::Wide32)
            return "Wide32";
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

    static_assert(BytecodeInfoTableSize <= size_t(Bytecode::Wide32),
                  "Base opcodes must not overlap the width prefixes");
    static_assert(size_t(Bytecode::Ldar15) - size_t(Bytecode::Ldar0) + 1 ==
                  size_t(n_fastpath_ldar_star));
    static_assert(size_t(Bytecode::Star15) - size_t(Bytecode::Star0) + 1 ==
                  size_t(n_fastpath_ldar_star));
    static_assert(size_t(Bytecode::Star0) == size_t(Bytecode::Ldar15) + 1);

}  // namespace cl

#endif  // CL_BYTECODE_H
