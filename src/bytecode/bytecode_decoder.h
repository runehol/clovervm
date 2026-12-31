#ifndef CL_BYTECODE_DECODER_H
#define CL_BYTECODE_DECODER_H

#include "bytecode/bytecode_instruction.h"
#include "bytecode/code_object.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <vector>

namespace cl
{
    using BytecodeBlockId = uint32_t;

    class BytecodeDecoder;

    class BytecodeInstructionIterator
    {
    public:
        using value_type = BytecodeInstruction;
        using difference_type = ptrdiff_t;
        using iterator_concept = std::bidirectional_iterator_tag;
        // Dereferencing decodes a value, not a legacy forward iterator
        // reference.
        using iterator_category = std::input_iterator_tag;
        using reference = BytecodeInstruction;
        using pointer = void;

        BytecodeInstructionIterator() = default;
        uint32_t instruction_index() const { return index_; }

        BytecodeInstruction operator*() const;
        BytecodeInstructionIterator &operator++();
        BytecodeInstructionIterator &operator--();

        BytecodeInstructionIterator operator++(int)
        {
            auto previous = *this;
            ++*this;
            return previous;
        }

        BytecodeInstructionIterator operator--(int)
        {
            auto previous = *this;
            --*this;
            return previous;
        }

        bool operator==(const BytecodeInstructionIterator &) const = default;

    private:
        friend class BytecodeInstructionRange;

        BytecodeInstructionIterator(const BytecodeDecoder *decoder,
                                    uint32_t first, uint32_t index,
                                    uint32_t end)
            : decoder_(decoder), first_(first), index_(index), end_(end)
        {
        }

        const BytecodeDecoder *decoder_ = nullptr;
        uint32_t first_ = 0;
        uint32_t index_ = 0;
        uint32_t end_ = 0;
    };

    class BytecodeInstructionRange
    {
    public:
        uint32_t size() const { return end_instruction_ - first_instruction_; }

        BytecodeInstructionIterator begin() const
        {
            return {decoder_, first_instruction_, first_instruction_,
                    end_instruction_};
        }

        BytecodeInstructionIterator end() const
        {
            return {decoder_, first_instruction_, end_instruction_,
                    end_instruction_};
        }

        auto rbegin() const { return std::make_reverse_iterator(end()); }
        auto rend() const { return std::make_reverse_iterator(begin()); }

    private:
        friend class BytecodeBlock;

        BytecodeInstructionRange(const BytecodeDecoder *decoder,
                                 uint32_t first_instruction,
                                 uint32_t end_instruction)
            : decoder_(decoder), first_instruction_(first_instruction),
              end_instruction_(end_instruction)
        {
        }

        const BytecodeDecoder *decoder_;
        uint32_t first_instruction_;
        uint32_t end_instruction_;
    };

    // Half-open instruction indices relative to the start of the block.
    struct ProtectedSpan
    {
        uint32_t first_instruction;
        uint32_t end_instruction;
        BytecodeBlockId handler_block_id;
    };

    class BytecodeBlock
    {
    public:
        BytecodeBlockId id() const { return id_; }
        uint32_t start_pc_offset() const;
        uint32_t end_pc_offset() const;

        const std::vector<BytecodeBlockId> &predecessors() const
        {
            return predecessors_;
        }

        const std::vector<BytecodeBlockId> &successors() const
        {
            return successors_;
        }

        // Sorted and disjoint, with exception table priority already resolved.
        std::span<const ProtectedSpan> protected_spans() const
        {
            return protected_spans_;
        }

        BytecodeInstructionRange instructions() const
        {
            return {decoder_, first_instruction_, end_instruction_};
        }

    private:
        friend class BytecodeDecoder;

        BytecodeBlock(const BytecodeDecoder *decoder, BytecodeBlockId id,
                      uint32_t first_instruction, uint32_t end_instruction)
            : decoder_(decoder), id_(id), first_instruction_(first_instruction),
              end_instruction_(end_instruction)
        {
        }

        void add_protected_span(uint32_t first, uint32_t end,
                                BytecodeBlockId handler_block_id);

        const BytecodeDecoder *decoder_;
        BytecodeBlockId id_;
        uint32_t first_instruction_;
        uint32_t end_instruction_;
        std::vector<BytecodeBlockId> predecessors_;
        std::vector<BytecodeBlockId> successors_;
        std::vector<ProtectedSpan> protected_spans_;
    };

    class BytecodeDecoder
    {
    public:
        static constexpr BytecodeBlockId InvalidBlockId =
            std::numeric_limits<BytecodeBlockId>::max();

        explicit BytecodeDecoder(const CodeObject &code_object);

        BytecodeDecoder(const BytecodeDecoder &) = delete;
        BytecodeDecoder &operator=(const BytecodeDecoder &) = delete;
        BytecodeDecoder(BytecodeDecoder &&) = delete;
        BytecodeDecoder &operator=(BytecodeDecoder &&) = delete;

        const std::vector<BytecodeBlock> &blocks() const { return blocks_; }
        BytecodeBlockId entry_block_id() const { return 0; }

        const std::vector<BytecodeBlockId> &exception_handler_block_ids() const
        {
            return exception_handler_block_ids_;
        }

    private:
        friend class BytecodeInstructionIterator;
        friend class BytecodeBlock;

        void build_blocks();
        uint32_t instruction_index_at(uint32_t pc_offset) const;
        void discard_unreachable_blocks();
        BytecodeInstruction decode_instruction_at(uint32_t pc_offset) const;

        const CodeObject &code_object_;
        InlineCacheTables inline_caches_;
        // One offset per semantic instruction, followed by the code size.
        std::vector<uint32_t> instruction_offsets_;
        std::vector<BytecodeBlock> blocks_;
        std::vector<BytecodeBlockId> exception_handler_block_ids_;
    };

    inline uint32_t BytecodeBlock::start_pc_offset() const
    {
        return decoder_->instruction_offsets_[first_instruction_];
    }

    inline uint32_t BytecodeBlock::end_pc_offset() const
    {
        return decoder_->instruction_offsets_[end_instruction_];
    }

}  // namespace cl

#endif  // CL_BYTECODE_DECODER_H
