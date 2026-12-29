#ifndef CL_BYTECODE_OPERANDS_H
#define CL_BYTECODE_OPERANDS_H

#include "bytecode/bytecode.h"
#include "util/compiler.h"
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace cl
{
    // As elsewhere in the VM, native integers are little-endian. Bytecode
    // fields may be unaligned, so copy their bytes instead of casting pointers.
    static_assert(std::endian::native == std::endian::little);

    template <OperandWidth Width>
    ALWAYSINLINE Bytecode read_opcode(const uint8_t *pc)
    {
        return Bytecode(pc[Width == OperandWidth::Default ? 0 : 1]);
    }

    struct BytecodeHeader
    {
        Bytecode opcode;
        OperandWidth width;

        constexpr const BytecodeInfo &info() const
        {
            return bytecode_info(opcode);
        }

        constexpr const BytecodeFormatInfo &layout() const
        {
            return info().format_info(width);
        }
    };

    constexpr bool is_width_prefix(Bytecode opcode)
    {
        return opcode >= Bytecode::Wide32;
    }

    // The caller supplies a complete header (two bytes for a prefixed entry).
    // Both the head and a standalone continuation use their own start PC.
    inline BytecodeHeader read_bytecode_header(const uint8_t *pc)
    {
        Bytecode opcode = Bytecode(pc[0]);
        OperandWidth width = OperandWidth::Default;
        if(is_width_prefix(opcode))
        {
            width = opcode == Bytecode::Wide16 ? OperandWidth::Wide16
                                               : OperandWidth::Wide32;
            opcode = Bytecode(pc[1]);
        }
        assert(supports_operand_width(opcode, width));
        return {opcode, width};
    }

    inline void write_bytecode_header(uint8_t *pc, Bytecode opcode,
                                      OperandWidth width)
    {
        assert(supports_operand_width(opcode, width));
        if(width != OperandWidth::Default)
            *pc++ = uint8_t(width == OperandWidth::Wide16 ? Bytecode::Wide16
                                                          : Bytecode::Wide32);
        *pc = uint8_t(opcode);
    }

    template <typename T> ALWAYSINLINE T read_unaligned(const uint8_t *p)
    {
        static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>);
        T value;
        std::memcpy(&value, p, sizeof(value));
        return value;
    }

    // The caller supplies a complete entry or bundle, starting at its prefix
    // when present. The dynamic result covers both int32_t and uint32_t.
    ALWAYSINLINE int64_t read_operand(const uint8_t *pc,
                                      BytecodeOperandInfo field)
    {
        const uint8_t *p = pc + field.offset;
        switch(field.size)
        {
            case 1:
                if(field.is_signed())
                    return read_unaligned<int8_t>(p);
                return read_unaligned<uint8_t>(p);
            case 2:
                if(field.is_signed())
                    return read_unaligned<int16_t>(p);
                return read_unaligned<uint16_t>(p);
            case 4:
                if(field.is_signed())
                    return read_unaligned<int32_t>(p);
                return read_unaligned<uint32_t>(p);
        }
        assert(false && "Invalid bytecode operand size");
        __builtin_unreachable();
    }

    template <const BytecodeFormatInfo &Layout, size_t Index>
    ALWAYSINLINE auto read_operand(const uint8_t *pc)
    {
        static_assert(Index < Layout.operand_count);
        constexpr auto field = Layout.operand(Index);
        using Result = std::conditional_t<field.is_signed(), int32_t, uint32_t>;
        return Result(read_operand(pc, field));
    }

    // Width selection and range errors belong to the builder.
    inline void write_operand(uint8_t *pc, BytecodeOperandInfo field,
                              int64_t value)
    {
        assert(field.size == 1 || field.size == 2 || field.size == 4);
        assert(field.fits(value));
        uint32_t bits = uint32_t(value);
        std::memcpy(pc + field.offset, &bits, field.size);
    }
}  // namespace cl

#endif  // CL_BYTECODE_OPERANDS_H
