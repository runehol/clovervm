#include "jit/bytecode_temporary_liveness.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

namespace cl::jit
{
    namespace
    {
        uint32_t largest_block_size(const BytecodeDecoder &decoder)
        {
            uint32_t largest = 0;
            for(const BytecodeBlock &block: decoder.blocks())
                largest = std::max(largest, block.instructions().size());
            return largest;
        }

        struct ExceptionalEdge
        {
            BytecodeBlockId handler_block_id;
            uint32_t first_instruction;
        };

        struct ExceptionalEdges
        {
            explicit ExceptionalEdges(const BytecodeDecoder &decoder)
                : offsets(decoder.blocks().size() + 1)
            {
                if(decoder.exception_handler_block_ids().empty())
                    return;

                std::vector<BytecodeBlockId> last_source(
                    decoder.blocks().size(), BytecodeDecoder::InvalidBlockId);
                for(const BytecodeBlock &block: decoder.blocks())
                {
                    // DEF only grows within a block. The first protected
                    // instruction leaves the most incoming values visible.
                    for(const ProtectedSpan &span: block.protected_spans())
                    {
                        BytecodeBlockId handler = span.handler_block_id;
                        if(last_source[handler] != block.id())
                        {
                            edges.push_back({handler, span.first_instruction});
                            last_source[handler] = block.id();
                        }
                    }
                    offsets[block.id() + 1] = edges.size();
                }
            }

            std::vector<size_t> offsets;
            std::vector<ExceptionalEdge> edges;
        };
    }  // namespace

    BytecodeTemporaryLiveness::BytecodeTemporaryLiveness(
        const CodeObject &code_object, const BytecodeDecoder &decoder)
        : live_in_(decoder.blocks().size(), code_object.n_temporaries),
          live_before_(
              code_object.n_temporaries == 0 ? 0 : largest_block_size(decoder),
              code_object.n_temporaries),
          scratch_(2, code_object.n_temporaries), order_(code_object)
    {
        if(order_.n_temporaries() == 0)
            return;

        const size_t block_count = decoder.blocks().size();
        const ExceptionalEdges exceptional(decoder);
        BitSetVector use(block_count, order_.n_temporaries());
        // The first rows hold whole-block definitions. Each additional row
        // holds the definitions preceding one exceptional edge.
        BitSetVector def(block_count + exceptional.edges.size(),
                         order_.n_temporaries());
        for(const BytecodeBlock &block: decoder.blocks())
        {
            BytecodeBlockId id = block.id();
            BitSetView block_use = use[id];
            BitSetView block_def = def[id];
            size_t edge = exceptional.offsets[id];
            size_t end = exceptional.offsets[id + 1];
            uint32_t index = 0;
            for(const BytecodeInstruction &instruction: block.instructions())
            {
                if(edge != end &&
                   exceptional.edges[edge].first_instruction == index)
                {
                    def[block_count + edge].copy_from(block_def);
                    ++edge;
                }
                for(BytecodeValueLocation source: instruction.sources())
                {
                    if(order_.is_temporary(source))
                    {
                        uint32_t temp = order_.temporary_index(source);
                        if(!block_def.test(temp))
                            block_use.set(temp);
                    }
                }
                for(BytecodeValueLocation destination:
                    instruction.destinations())
                    if(order_.is_temporary(destination))
                        block_def.set(order_.temporary_index(destination));
                ++index;
            }
            assert(edge == end);
        }

        BitSetView live = scratch_[0];
        BitSetView handler_live = scratch_[1];
        bool changed;
        do
        {
            changed = false;
            for(const BytecodeBlock &block:
                std::views::reverse(decoder.blocks()))
            {
                BytecodeBlockId id = block.id();
                union_successors(block, live);
                live.subtract(def[id]);
                live |= use[id];
                for(size_t edge = exceptional.offsets[id];
                    edge < exceptional.offsets[id + 1]; ++edge)
                {
                    BytecodeBlockId handler =
                        exceptional.edges[edge].handler_block_id;
                    handler_live.copy_from(live_in_[handler]);
                    handler_live.subtract(def[block_count + edge]);
                    live |= handler_live;
                }
                if(live != live_in_[id])
                {
                    live_in_[id].copy_from(live);
                    changed = true;
                }
            }
        }
        while(changed);
    }

    void BytecodeTemporaryLiveness::union_successors(const BytecodeBlock &block,
                                                     BitSetView live)
    {
        live.clear_all();
        for(BytecodeBlockId successor: block.successors())
            live |= live_in_[successor];
    }

    void BytecodeTemporaryLiveness::prepare_block(const BytecodeBlock &block)
    {
        if(order_.n_temporaries() == 0)
            return;

        BitSetView live = scratch_[0];
        union_successors(block, live);
        std::span<const ProtectedSpan> spans = block.protected_spans();
        prepared_instruction_count_ = block.instructions().size();
        uint32_t index = prepared_instruction_count_;
        for(const BytecodeInstruction &instruction:
            std::views::reverse(block.instructions()))
        {
            --index;
            for(BytecodeValueLocation destination: instruction.destinations())
                if(order_.is_temporary(destination))
                    live.clear(order_.temporary_index(destination));
            for(BytecodeValueLocation source: instruction.sources())
                if(order_.is_temporary(source))
                    live.set(order_.temporary_index(source));

            // A throwing instruction may leave its destination unwritten.
            if(!spans.empty() && index < spans.back().end_instruction)
            {
                const ProtectedSpan &span = spans.back();
                live |= live_in_[span.handler_block_id];
                if(index == span.first_instruction)
                    spans = spans.first(spans.size() - 1);
            }
            live_before_[index].copy_from(live);
        }
        assert(index == 0 && spans.empty());
        assert(live == live_in_[block.id()]);
    }
}  // namespace cl::jit
