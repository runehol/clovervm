#ifndef CL_BYTECODE_INSTRUCTION_H
#define CL_BYTECODE_INSTRUCTION_H

#include "bytecode/bytecode_operands.h"
#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl
{
    class AttributeMutationInlineCache;
    class AttributeReadInlineCache;
    class BytecodeDecoder;
    class CodeObject;
    class ModuleGlobalMutationInlineCache;
    class ModuleGlobalReadInlineCache;
    struct FunctionCallInlineCache;
    struct InlineCacheTables;
    struct KeywordCallInlineCache;
    struct ExpandedCallInlineCache;
    struct OperatorInlineCache;

    struct BytecodeOperand
    {
        BytecodeOperandKind kind;
        // Covers signed and unsigned 32-bit fields. Registers are logical
        // indices and branch displacements remain relative.
        int64_t value;

        RegisterIndex register_index() const
        {
            assert(kind == BytecodeOperandKind::Register);
            assert(value >= 0 && std::in_range<RegisterIndex>(value));
            return RegisterIndex(value);
        }
    };

    enum class BytecodeValueLocationKind : uint8_t
    {
        Accumulator,
        StackSlot,
    };

    struct BytecodeValueLocation
    {
        BytecodeValueLocationKind kind;
        int32_t frame_offset;

        static BytecodeValueLocation accumulator()
        {
            return {BytecodeValueLocationKind::Accumulator, 0};
        }

        static BytecodeValueLocation stack_slot(int32_t frame_offset)
        {
            return {BytecodeValueLocationKind::StackSlot, frame_offset};
        }

        bool is_accumulator() const
        {
            return kind == BytecodeValueLocationKind::Accumulator;
        }

        bool is_stack_slot() const
        {
            return kind == BytecodeValueLocationKind::StackSlot;
        }
    };

    class BytecodeInstruction
    {
    public:
        // Every offset is relative to the CodeObject passed to
        // decode_instruction(). Interpreter PCs are pointers and are not
        // stored in a decoded instruction.
        Bytecode encoded_opcode() const { return header_.opcode; }
        OperandWidth width() const { return header_.width; }
        Bytecode semantic_opcode() const { return semantic_opcode_; }
        uint32_t pc_offset() const { return pc_offset_; }
        uint32_t next_pc_offset() const { return next_pc_offset_; }
        std::optional<uint32_t> continuation_pc_offset() const
        {
            return continuation_pc_offset_;
        }
        std::optional<uint32_t> jump_target_pc_offset() const
        {
            return jump_target_pc_offset_;
        }

        BytecodeControlFlow control_flow() const
        {
            return header_.info().control_flow;
        }

        const std::vector<BytecodeOperand> &operands() const
        {
            return operands_;
        }

        const std::vector<BytecodeValueLocation> &sources() const
        {
            return sources_;
        }

        const std::vector<BytecodeValueLocation> &destinations() const
        {
            return destinations_;
        }

        const AttributeReadInlineCache *attribute_read_cache() const;
        const AttributeMutationInlineCache *attribute_mutation_cache() const;
        const ModuleGlobalReadInlineCache *module_global_read_cache() const;
        const ModuleGlobalMutationInlineCache *
        module_global_mutation_cache() const;
        const FunctionCallInlineCache *function_call_cache() const;
        const KeywordCallInlineCache *keyword_call_cache() const;
        const ExpandedCallInlineCache *expanded_call_cache() const;
        const OperatorInlineCache *operator_cache() const;

    private:
        friend class BytecodeDecoder;
        friend BytecodeInstruction decode_instruction(const CodeObject &,
                                                      uint32_t);

        class EffectsBuilder;
        static void decode_value_effects(const CodeObject &,
                                         BytecodeInstruction &);

        const BytecodeOperand *cache_operand() const;

        template <typename Cache>
        const Cache *
        cache_at(BytecodeOperandKind expected_kind,
                 const std::vector<Cache> InlineCacheTables::*table) const;

        BytecodeHeader header_{Bytecode::Invalid, OperandWidth::Default};
        Bytecode semantic_opcode_ = Bytecode::Invalid;
        uint32_t pc_offset_ = 0;
        uint32_t next_pc_offset_ = 0;
        std::optional<uint32_t> continuation_pc_offset_;
        std::optional<uint32_t> jump_target_pc_offset_;

        std::vector<BytecodeOperand> operands_;
        std::vector<BytecodeValueLocation> sources_;
        std::vector<BytecodeValueLocation> destinations_;

        const InlineCacheTables *inline_cache_tables_ = nullptr;
    };

    // Structural scans and full decoding must agree on the complete bundle.
    // As with other compiler invariants, validate the encoding in Debug builds.
    inline BytecodeHeader read_instruction_header(std::span<const uint8_t> code,
                                                  uint32_t pc_offset)
    {
        assert(code.size() <= UINT32_MAX && pc_offset < code.size());
        const uint8_t *pc = code.data() + pc_offset;
        assert(!is_width_prefix(Bytecode(pc[0])) ||
               code.size() - pc_offset >= 2);
        BytecodeHeader header = read_bytecode_header(pc);
#ifndef NDEBUG
        const auto &layout = header.layout();
        assert(layout.length() <= code.size() - pc_offset);
        if(layout.continuation_offset)
        {
            const uint8_t *tail = pc + layout.continuation_offset;
            assert(!is_width_prefix(Bytecode(tail[0])) ||
                   layout.length() - layout.continuation_offset >= 2);
            BytecodeHeader continuation = read_bytecode_header(tail);
            assert(continuation.width == header.width);
            assert(continuation.opcode == continuation_opcode(header.opcode));
        }
#endif
        return header;
    }

    inline uint32_t jump_target_offset(uint32_t next_pc, int32_t displacement,
                                       [[maybe_unused]] uint32_t code_size)
    {
        int64_t target = int64_t(next_pc) + displacement;
        assert(target >= 0 && target < code_size);
        return uint32_t(target);
    }

    BytecodeInstruction decode_instruction(const CodeObject &code_object,
                                           uint32_t pc_offset);

}  // namespace cl

#endif  // CL_BYTECODE_INSTRUCTION_H
