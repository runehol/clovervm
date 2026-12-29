#ifndef CL_CODE_OBJECT_PRINT_H
#define CL_CODE_OBJECT_PRINT_H

#include "builtin_types/bytes.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "bytecode/bytecode_instruction.h"
#include "bytecode/code_object.h"
#include "object_model/class_object.h"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <fmt/xchar.h>
#include <initializer_list>
#include <utility>

namespace cl
{
    template <typename Out> Out format_string_contents(Out out, String *str)
    {
        for(uint32_t idx = 0; idx < str->count.extract(); ++idx)
        {
            wchar_t ch = str->data[idx];
            switch(ch)
            {
                case L'\\':
                    out = fmt::format_to(out, "\\\\");
                    break;
                case L'"':
                    out = fmt::format_to(out, "\\\"");
                    break;
                case L'\n':
                    out = fmt::format_to(out, "\\n");
                    break;
                case L'\r':
                    out = fmt::format_to(out, "\\r");
                    break;
                case L'\t':
                    out = fmt::format_to(out, "\\t");
                    break;
                default:
                    if(ch >= 0x20 && ch <= 0x7e)
                    {
                        out = fmt::format_to(out, "{}", static_cast<char>(ch));
                    }
                    else
                    {
                        out = fmt::format_to(out, "\\u{:04x}",
                                             static_cast<uint32_t>(ch));
                    }
                    break;
            }
        }
        return out;
    }

    template <typename Out> Out format_string_constant(Out out, String *str)
    {
        out = fmt::format_to(out, "\"");
        out = format_string_contents(out, str);
        return fmt::format_to(out, "\"");
    }

    template <typename Out> Out format_bytes_constant(Out out, Bytes *bytes)
    {
        out = fmt::format_to(out, "b'");
        for(uint8_t byte: bytes_view(TValue<Bytes>::from_oop(bytes)))
        {
            switch(byte)
            {
                case '\\':
                    out = fmt::format_to(out, "\\\\");
                    break;
                case '\'':
                    out = fmt::format_to(out, "\\'");
                    break;
                case '\t':
                    out = fmt::format_to(out, "\\t");
                    break;
                case '\n':
                    out = fmt::format_to(out, "\\n");
                    break;
                case '\r':
                    out = fmt::format_to(out, "\\r");
                    break;
                default:
                    if(byte >= 0x20 && byte <= 0x7e)
                    {
                        out =
                            fmt::format_to(out, "{}", static_cast<char>(byte));
                    }
                    else
                    {
                        out = fmt::format_to(out, "\\x{:02x}", byte);
                    }
                    break;
            }
        }
        return fmt::format_to(out, "'");
    }

    template <typename Out> Out format_tuple_constant(Out out, Tuple *tuple)
    {
        fmt::format_to(out, "(");
        for(size_t idx = 0; idx < tuple->size(); ++idx)
        {
            if(idx > 0)
            {
                fmt::format_to(out, ", ");
            }
            Value item = tuple->item_unchecked(idx);
            if(has_native_layout<String>(item))
            {
                out = format_string_constant(out, item.get_ptr<String>());
            }
            else if(item.is_smi())
            {
                fmt::format_to(out, "{}", item.get_smi());
            }
            else
            {
                fmt::format_to(out, "<object>");
            }
        }
        if(tuple->size() == 1)
        {
            fmt::format_to(out, ",");
        }
        return fmt::format_to(out, ")");
    }

    template <typename Out> Out format_class_constant(Out out, ClassObject *cls)
    {
        out = fmt::format_to(out, "<class ");
        out = format_string_contents(out, cls->get_name().extract());
        return fmt::format_to(out, ">");
    }
}  // namespace cl

template <> struct fmt::formatter<cl::RuntimeIntrinsic0>
{
    constexpr auto parse(format_parse_context &ctx) { return ctx.end(); }

    template <typename FormatContext>
    auto format(const cl::RuntimeIntrinsic0 intrinsic, FormatContext &ctx) const
        -> decltype(ctx.out())
    {
        auto &&out = ctx.out();
        switch(intrinsic)
        {
            case cl::RuntimeIntrinsic0::Globals:
                return fmt::format_to(out, "Globals");
            case cl::RuntimeIntrinsic0::Locals:
                return fmt::format_to(out, "Locals");
            case cl::RuntimeIntrinsic0::ImportStar:
                return fmt::format_to(out, "ImportStar");
        }
        return fmt::format_to(out, "<unknown>");
    }
};

template <> struct fmt::formatter<cl::Bytecode>
{
    constexpr auto parse(format_parse_context &ctx) { return ctx.end(); }

    template <typename FormatContext>
    auto format(const cl::Bytecode b, FormatContext &ctx) const
        -> decltype(ctx.out())
    {
        return fmt::format_to(ctx.out(), "{}", cl::bytecode_name(b));
    }
};
template <> struct fmt::formatter<cl::CodeObject>
{
    constexpr auto parse(format_parse_context &ctx) { return ctx.end(); }

    template <typename Out>
    void print_reg(Out &out, const cl::CodeObject &code_obj,
                   cl::RegisterIndex reg) const
    {
        int32_t offset = code_obj.frame_offset_for_register(reg);
        if(offset >= 0)
            fmt::format_to(out, "p{}", reg);
        else
            fmt::format_to(out, "r{}", -offset - 1);
    }

    template <typename Out>
    void print_reg_span(Out &out, const cl::CodeObject &code_obj,
                        cl::RegisterIndex first_reg, int64_t count) const
    {
        fmt::format_to(out, "{{");
        print_reg(out, code_obj, first_reg);
        if(count < 2)
            fmt::format_to(out, ":{}", count);
        else
        {
            fmt::format_to(out, "..");
            int64_t last_reg = first_reg + count - 1;
            assert(std::in_range<cl::RegisterIndex>(last_reg));
            print_reg(out, code_obj, cl::RegisterIndex(last_reg));
        }
        fmt::format_to(out, "}}");
    }

    template <typename Out>
    void print_operand(Out &out, const cl::CodeObject &code_obj,
                       const cl::BytecodeInstruction &instruction,
                       size_t idx) const
    {
        using K = cl::BytecodeOperandKind;
        const auto &operand = instruction.operands()[idx];
        int64_t value = operand.value;
        switch(operand.kind)
        {
            case K::Register:
                print_reg(out, code_obj, operand.register_index());
                break;
            case K::Constant:
                fmt::format_to(out, "c[{}]", value);
                break;
            case K::Smi:
            case K::Count:
            case K::ArgumentCount:
            case K::KeywordCount:
            case K::ImportLevel:
            case K::NativeTarget:
                fmt::format_to(out, "{}", value);
                break;
            case K::SlotCountU16:
                fmt::format_to(out, "#{}", value);
                break;
            case K::RelativeJumpI16:
                fmt::format_to(out, "{}", *instruction.jump_target_pc_offset());
                break;
            case K::RuntimeIntrinsic:
                fmt::format_to(out, "{}", cl::RuntimeIntrinsic0(value));
                break;
            case K::AttributeReadCache:
                fmt::format_to(out, "read_ic[{}]", value);
                break;
            case K::AttributeMutationCache:
                fmt::format_to(out, "mutation_ic[{}]", value);
                break;
            case K::ModuleGlobalReadCache:
                fmt::format_to(out, "module_global_read_ic[{}]", value);
                break;
            case K::ModuleGlobalMutationCache:
                fmt::format_to(out, "module_global_mutation_ic[{}]", value);
                break;
            case K::FunctionCallCache:
                fmt::format_to(out, "call_ic[{}]", value);
                break;
            case K::KeywordCallCache:
                fmt::format_to(out, "keyword_call_ic[{}]", value);
                break;
            case K::ExpandedCallCache:
                fmt::format_to(out, "expanded_call_cache[{}]", value);
                break;
            case K::OperatorCache:
                fmt::format_to(out, "operator_ic[{}]", value);
                break;
        }
    }

    template <typename Out>
    uint32_t disassemble_instruction(const cl::CodeObject &code_obj, Out &out,
                                     uint32_t pc_offset) const
    {
        return disassemble_instruction(
            code_obj, out, cl::decode_instruction(code_obj, pc_offset));
    }

    template <typename Out>
    uint32_t
    disassemble_instruction(const cl::CodeObject &code_obj, Out &out,
                            const cl::BytecodeInstruction &instruction) const
    {
        using B = cl::Bytecode;
        B opcode = instruction.encoded_opcode();
        fmt::format_to(out, "{:5d} ", instruction.pc_offset());
        switch(instruction.width())
        {
            case cl::OperandWidth::Default:
                break;
            case cl::OperandWidth::Wide16:
                fmt::format_to(out, "{} ", B::Wide16);
                break;
            case cl::OperandWidth::Wide32:
                fmt::format_to(out, "{} ", B::Wide32);
                break;
        }
        fmt::format_to(out, "{}", opcode);

        const auto &operands = instruction.operands();
        auto print = [&](size_t idx) {
            print_operand(out, code_obj, instruction, idx);
        };
        auto span = [&](size_t idx, int64_t count) {
            print_reg_span(out, code_obj, operands[idx].register_index(),
                           count);
        };
        auto print_fields =
            [&](std::initializer_list<const char *> labels = {}) {
                assert(labels.size() == 0 || labels.size() == operands.size());
                for(size_t i = 0; i < operands.size(); ++i)
                {
                    fmt::format_to(out, "{}{}", i == 0 ? " " : ", ",
                                   labels.size() ? labels.begin()[i] : "");
                    print(i);
                }
            };

        switch(opcode)
        {
            case B::DictNextEntry:
                print_fields({"", "index=", "entry="});
                break;
            case B::DictProbeStart:
                print_fields({"", "generation=", "hash_index="});
                break;
            case B::DictTryStringKeyedInsertIfAbsent:
            case B::DictTryStringKeyedSetDefault:
                print_fields({"", "key=", "default=", "result="});
                break;
            case B::DictTryStringKeyedPop:
                print_fields({"", "key=", "result="});
                break;
            case B::DictInsertNew:
                print_fields({"", "hash_index=", "first_tombstone_index=",
                              "hash=", "key=", "value="});
                break;
            case B::DictOverwriteEntry:
                print_fields({"", "entry=", "value="});
                break;
            case B::DictDeleteEntry:
                print_fields({"", "hash_index="});
                break;
            case B::CreateList:
            case B::CreateTuple:
            case B::CreateDict:
                fmt::format_to(out, " ");
                span(0, operands[1].value * (opcode == B::CreateDict ? 2 : 1));
                break;
            case B::CallExpanded:
            case B::CallMethodExpanded:
                fmt::format_to(out, " ");
                if(opcode == B::CallMethodExpanded)
                    span(0, 2);
                else
                    print(0);
                fmt::format_to(out, ", containers=");
                print(1);
                fmt::format_to(out, ", first_arg=");
                print(2);
                fmt::format_to(out, ", ");
                print(3);
                break;
            case B::CallPositional:
            case B::CallMethodPositional:
            case B::CallKeyword:
            case B::CallMethodKeyword:
                {
                    bool method = opcode == B::CallMethodPositional ||
                                  opcode == B::CallMethodKeyword;
                    fmt::format_to(out, " ");
                    if(method)
                        span(0, operands[1].value + 2);
                    else
                    {
                        print(0);
                        fmt::format_to(out, ", ");
                        span(1, operands[2].value);
                    }
                    if(opcode == B::CallKeyword ||
                       opcode == B::CallMethodKeyword)
                    {
                        size_t values = method ? 2 : 3;
                        size_t names = values + 2;
                        fmt::format_to(out, ", kw_values=");
                        span(values, operands[values + 1].value);
                        fmt::format_to(out, ", kw=");
                        cl::Value constant =
                            code_obj.constant_table[operands[names].value]
                                .value();
                        if(cl::has_native_layout<cl::Tuple>(constant))
                            out = cl::format_tuple_constant(
                                out, constant.get_ptr<cl::Tuple>());
                        else
                            print(names);
                    }
                    fmt::format_to(out, ", ");
                    print(operands.size() - 1);
                    break;
                }
            default:
                // Compact loads and stores already identify their register in
                // the mnemonic. Their decoded register is implicit.
                if(opcode < B::Ldar0 || opcode > B::Star15)
                    print_fields();
                break;
        }
        fmt::format_to(out, "\n");
        return instruction.next_pc_offset();
    }

    template <typename FormatContext>
    auto format(const cl::CodeObject &code_obj, FormatContext &ctx) const
        -> decltype(ctx.out())
    {
        auto &&out = ctx.out();
        fmt::format_to(out, "Code object:\n");

        for(uint32_t pc = 0; pc < code_obj.size();)
        {
            pc = disassemble_instruction(code_obj, out, pc);
        }

        if(!code_obj.exception_table.empty())
        {
            fmt::format_to(out, "Exception table:\n");
            for(const cl::ExceptionTableEntry &entry: code_obj.exception_table)
            {
                fmt::format_to(out, "    {}..{} -> {}\n", entry.start_pc,
                               entry.end_pc, entry.handler_pc);
            }
        }

        for(uint32_t cidx = 0; cidx < code_obj.constant_table.size(); ++cidx)
        {
            fmt::format_to(out, "Constant {}: ", cidx);
            cl::Value c = code_obj.constant_table[cidx].value();
            if(c.is_smi())
            {
                fmt::format_to(out, "{}", c.get_smi());
            }
            else if(c.is_ptr() && c.get_ptr<cl::Object>()->native_layout_id() ==
                                      cl::NativeLayoutId::CodeObject)
            {
                fmt::format_to(out, "{}", *c.get_ptr<cl::CodeObject>());
            }
            else if(c.is_ptr() && c.get_ptr<cl::Object>()->native_layout_id() ==
                                      cl::NativeLayoutId::String)
            {
                out = cl::format_string_constant(out, c.get_ptr<cl::String>());
            }
            else if(c.is_ptr() && c.get_ptr<cl::Object>()->native_layout_id() ==
                                      cl::NativeLayoutId::Bytes)
            {
                out = cl::format_bytes_constant(out, c.get_ptr<cl::Bytes>());
            }
            else if(c.is_ptr() && c.get_ptr<cl::Object>()->native_layout_id() ==
                                      cl::NativeLayoutId::Tuple)
            {
                out = cl::format_tuple_constant(out, c.get_ptr<cl::Tuple>());
            }
            else if(c.is_ptr() && c.get_ptr<cl::Object>()->native_layout_id() ==
                                      cl::NativeLayoutId::ClassObject)
            {
                out = cl::format_class_constant(out,
                                                c.get_ptr<cl::ClassObject>());
            }
            fmt::format_to(out, "\n");
        }
        return out;
    }
};

#endif  // CL_CODE_OBJECT_PRINT_H
