#include "bytecode/bytecode_decoder.h"

#include "bytecode/bytecode_operands.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>

namespace cl
{
    static bool is_jump(BytecodeControlFlow control_flow)
    {
        return control_flow == BytecodeControlFlow::ConditionalJump ||
               control_flow == BytecodeControlFlow::UnconditionalJump;
    }

    static uint32_t jump_target_offset(const CodeObject &code_object,
                                       uint32_t pc_offset,
                                       const BytecodeInfo &info)
    {
        int8_t operand_offset = info.relative_jump_operand_offset();
        assert(operand_offset >= 0);
        uint32_t displacement_offset = pc_offset + uint32_t(operand_offset);
        assert(displacement_offset + 2 <= code_object.size());
        int32_t displacement =
            read_unaligned<int16_t>(&code_object.code[displacement_offset]);
        int64_t target = int64_t(displacement_offset) + 2 + displacement;
        assert(target >= 0);
        assert(target < int64_t(code_object.size()));
        return uint32_t(target);
    }

    BytecodeInstruction BytecodeInstructionIterator::operator*() const
    {
        assert(index_ < end_);
        return decoder_->decode_instruction_at(
            decoder_->instruction_offsets_[index_]);
    }

    BytecodeInstructionIterator &BytecodeInstructionIterator::operator++()
    {
        assert(index_ < end_);
        ++index_;
        return *this;
    }

    BytecodeInstructionIterator &BytecodeInstructionIterator::operator--()
    {
        assert(index_ > first_);
        --index_;
        return *this;
    }

    BytecodeDecoder::BytecodeDecoder(const CodeObject &code_object)
        : code_object_(code_object), inline_caches_(code_object.inline_caches)
    {
        build_blocks();
    }

    uint32_t BytecodeDecoder::instruction_index_at(uint32_t pc_offset) const
    {
        // The final offset is the exclusive end of the instruction range.
        std::vector<uint32_t>::const_iterator position =
            std::lower_bound(instruction_offsets_.begin(),
                             instruction_offsets_.end() - 1, pc_offset);
        return static_cast<uint32_t>(position - instruction_offsets_.begin());
    }

    void BytecodeDecoder::build_blocks()
    {
        assert(code_object_.size() <= std::numeric_limits<uint32_t>::max());
        uint32_t code_size = uint32_t(code_object_.size());
        assert(code_size > 0);

        std::vector<bool> leaders(code_size + 1, false);
        std::vector<bool> exception_handler_offsets(code_size, false);
        leaders[0] = true;
        for(uint32_t pc_offset = 0; pc_offset < code_size;)
        {
            Bytecode opcode = Bytecode(code_object_.code[pc_offset]);
            assert(is_valid_bytecode(opcode));
            const BytecodeInfo &info = bytecode_info(opcode);
            uint32_t next_pc_offset = pc_offset + bytecode_length(opcode);
            assert(next_pc_offset <= code_size);
            instruction_offsets_.push_back(pc_offset);

            if(is_jump(info.control_flow))
            {
                uint32_t target =
                    jump_target_offset(code_object_, pc_offset, info);
                leaders[target] = true;
            }

            if(info.control_flow != BytecodeControlFlow::Sequential &&
               next_pc_offset < code_size)
            {
                leaders[next_pc_offset] = true;
            }
            pc_offset = next_pc_offset;
        }

        uint32_t instruction_count =
            static_cast<uint32_t>(instruction_offsets_.size());
        instruction_offsets_.push_back(code_size);

        for(const ExceptionTableEntry &entry: code_object_.exception_table)
        {
            assert(entry.handler_pc < code_size);
            leaders[entry.handler_pc] = true;
            exception_handler_offsets[entry.handler_pc] = true;
        }

        std::vector<uint32_t> block_starts;
        for(uint32_t index = 0; index < instruction_count; ++index)
        {
            uint32_t pc_offset = instruction_offsets_[index];
            if(leaders[pc_offset])
            {
                block_starts.push_back(index);
            }
        }

        assert(block_starts.size() ==
               static_cast<size_t>(std::ranges::count(leaders, true)));

        std::vector<BytecodeBlockId> block_at_offset(code_size, InvalidBlockId);
        blocks_.reserve(block_starts.size());
        for(size_t idx = 0; idx < block_starts.size(); ++idx)
        {
            uint32_t start = block_starts[idx];
            uint32_t end = idx + 1 < block_starts.size() ? block_starts[idx + 1]
                                                         : instruction_count;
            BytecodeBlockId id = BytecodeBlockId(idx);
            uint32_t start_pc = instruction_offsets_[start];
            block_at_offset[start_pc] = id;
            blocks_.push_back(BytecodeBlock(this, id, start, end));
            if(exception_handler_offsets[start_pc])
            {
                exception_handler_block_ids_.push_back(id);
            }
        }

        for(BytecodeBlock &block: blocks_)
        {
            uint32_t last_pc_offset =
                instruction_offsets_[block.end_instruction_ - 1];
            Bytecode opcode = Bytecode(code_object_.code[last_pc_offset]);
            const BytecodeInfo &info = bytecode_info(opcode);
            if(info.control_flow == BytecodeControlFlow::Sequential ||
               info.control_flow == BytecodeControlFlow::ConditionalJump)
            {
                if(block.end_pc_offset() < code_size)
                {
                    BytecodeBlockId successor =
                        block_at_offset[block.end_pc_offset()];
                    assert(successor != InvalidBlockId);
                    block.successors_.push_back(successor);
                }
            }
            if(is_jump(info.control_flow))
            {
                uint32_t target =
                    jump_target_offset(code_object_, last_pc_offset, info);
                BytecodeBlockId successor = block_at_offset[target];
                assert(successor != InvalidBlockId);
                block.successors_.push_back(successor);
            }
        }

        for(BytecodeBlock &block: blocks_)
        {
            for(BytecodeBlockId successor: block.successors_)
            {
                blocks_[successor].predecessors_.push_back(block.id_);
            }
        }
        discard_unreachable_blocks();
        assert(blocks_.front().predecessors_.empty());

        // Pruning can renumber handlers. Use their final IDs for all spans.
        for(BytecodeBlockId handler: exception_handler_block_ids_)
            block_at_offset[blocks_[handler].start_pc_offset()] = handler;

        for(const ExceptionTableEntry &entry: code_object_.exception_table)
        {
            BytecodeBlockId handler = block_at_offset[entry.handler_pc];
            assert(handler != InvalidBlockId);
            uint32_t first = instruction_index_at(entry.start_pc);
            uint32_t end = instruction_index_at(entry.end_pc);
            std::vector<BytecodeBlock>::iterator block =
                std::ranges::upper_bound(blocks_, first, {},
                                         &BytecodeBlock::end_instruction_);
            for(; block != blocks_.end() && block->first_instruction_ < end;
                ++block)
            {
                uint32_t start = block->first_instruction_;
                block->add_protected_span(
                    std::max(first, start) - start,
                    std::min(end, block->end_instruction_) - start, handler);
            }
        }
    }

    void BytecodeBlock::add_protected_span(uint32_t first, uint32_t end,
                                           BytecodeBlockId handler_block_id)
    {
        // Earlier table entries win. Fill only the gaps between their spans.
        std::vector<ProtectedSpan>::iterator span = std::ranges::upper_bound(
            protected_spans_, first, {}, &ProtectedSpan::end_instruction);
        while(first < end && span != protected_spans_.end() &&
              span->first_instruction < end)
        {
            if(first < span->first_instruction)
            {
                span = protected_spans_.insert(
                    span, {first, span->first_instruction, handler_block_id});
                ++span;
            }
            first = span->end_instruction;
            ++span;
        }
        if(first < end)
            protected_spans_.insert(span, {first, end, handler_block_id});
    }

    void BytecodeDecoder::discard_unreachable_blocks()
    {
        std::vector<bool> reachable(blocks_.size(), false);
        std::vector<BytecodeBlockId> pending = exception_handler_block_ids_;
        pending.push_back(entry_block_id());
        while(!pending.empty())
        {
            BytecodeBlockId block_id = pending.back();
            pending.pop_back();
            if(reachable[block_id])
            {
                continue;
            }
            reachable[block_id] = true;
            for(BytecodeBlockId successor: blocks_[block_id].successors_)
            {
                pending.push_back(successor);
            }
        }

        if(std::ranges::all_of(reachable, [](bool value) { return value; }))
        {
            return;
        }

        std::vector<BytecodeBlockId> new_id(blocks_.size(), InvalidBlockId);
        std::vector<BytecodeBlock> reachable_blocks;
        reachable_blocks.reserve(blocks_.size());
        for(size_t index = 0; index < blocks_.size(); ++index)
        {
            if(!reachable[index])
            {
                continue;
            }
            BytecodeBlockId id =
                static_cast<BytecodeBlockId>(reachable_blocks.size());
            new_id[index] = id;
            const BytecodeBlock &block = blocks_[index];
            reachable_blocks.push_back(BytecodeBlock(
                this, id, block.first_instruction_, block.end_instruction_));
        }

        for(size_t index = 0; index < blocks_.size(); ++index)
        {
            if(!reachable[index])
            {
                continue;
            }
            BytecodeBlock &block = reachable_blocks[new_id[index]];
            for(BytecodeBlockId old_successor: blocks_[index].successors_)
            {
                BytecodeBlockId successor = new_id[old_successor];
                assert(successor != InvalidBlockId);
                block.successors_.push_back(successor);
                reachable_blocks[successor].predecessors_.push_back(block.id_);
            }
        }

        for(BytecodeBlockId &handler: exception_handler_block_ids_)
        {
            handler = new_id[handler];
            assert(handler != InvalidBlockId);
        }
        blocks_ = std::move(reachable_blocks);
    }

    BytecodeInstruction
    BytecodeDecoder::decode_instruction_at(uint32_t pc_offset) const
    {
        BytecodeInstruction instruction =
            cl::decode_instruction(code_object_, pc_offset);
        instruction.inline_cache_tables_ = &inline_caches_;
        return instruction;
    }

}  // namespace cl
