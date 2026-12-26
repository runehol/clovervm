#ifndef CL_JIT_REGALLOC_NUMBERING_H
#define CL_JIT_REGALLOC_NUMBERING_H

#include "jit/control_flow_graph.h"
#include "jit/regalloc/problem.h"
#include "util/result.h"

#include <cassert>
#include <cstddef>
#include <type_traits>

namespace cl::jit::regalloc
{
    // Entry, every instruction (including the terminator) and exit each
    // occupy an Early/Late pair. Only branches can use the exit pair.
    struct BlockPositions
    {
        Position start;
        Position exit;
        Position stop;  // Exclusive bound on live coverage in this block.

        Position parameters() const { return late(start); }
        Position instruction(size_t index) const
        {
            return next(start) + 2 * index;
        }
        size_t instruction_index(Position position) const
        {
            assert(next(start) <= position && position < exit);
            assert(position == early(position));
            return (position - next(start)) / 2;
        }
        Position next_block() const { return next(exit); }
    };

    // Repeat in graph order on the unchanged MachineSSA graph at publication.
    // The visitor returns void or Result<void, Error>.
    template <typename Visit>
    auto for_each_numbered_block(const ControlFlowGraph &graph, Visit &&visit)
        -> std::invoke_result_t<Visit &, const Block &, const BlockPositions &>
    {
        using R = std::invoke_result_t<Visit &, const Block &,
                                       const BlockPositions &>;
        Position start = 0;
        for(const Block *block: graph.blocks())
        {
            const Position exit =
                next(start) + 2 * block->instruction_ids().size();
            const Position stop =
                block->block_successor_edges().empty() ? exit : late(exit);
            const BlockPositions positions{start, exit, stop};
            if constexpr(std::is_void_v<R>)
                visit(*block, positions);
            else
                CL_TRY(visit(*block, positions));
            start = positions.next_block();
        }
        if constexpr(!std::is_void_v<R>)
            return R::ok();
    }
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_NUMBERING_H
