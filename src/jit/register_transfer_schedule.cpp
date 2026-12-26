#include "jit/register_transfer_schedule.h"

#include "jit/regalloc/numbering.h"
#include "jit/regalloc/publication.h"

#include <cassert>
#include <utility>

namespace cl::jit
{
    RegisterTransferSchedule RegisterTransferSchedule::attach_transfers(
        const ControlFlowGraph &graph, regalloc::RegisterTransferPlan &&plan)
    {
        RegisterTransferSchedule schedule;
        auto split = plan.splits.begin();
        regalloc::for_each_numbered_block(
            graph,
            [&](const Block &block, const regalloc::BlockPositions &positions) {
                // Only branching blocks include their exit in [start, stop).
                while(split != plan.splits.end() &&
                      split->first < positions.stop)
                {
                    auto &[position, transfers] = *split;
                    if(position == positions.exit)
                        schedule.exits_[block.id()].regular =
                            std::move(transfers);
                    else
                    {
                        const size_t index =
                            positions.instruction_index(position);
                        const InstructionId id = block.instruction_ids()[index];
                        schedule.instructions_[id].regular =
                            std::move(transfers);
                    }
                    ++split;
                }
            });
        assert(split == plan.splits.end());

        for(auto &[id, transfers]: plan.edges)
            schedule.edges_[id].regular = std::move(transfers);
        return schedule;
    }
}  // namespace cl::jit
