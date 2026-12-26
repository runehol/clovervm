#ifndef CL_JIT_REGISTER_TRANSFER_SCHEDULE_H
#define CL_JIT_REGISTER_TRANSFER_SCHEDULE_H

#include "jit/transfer_schedule.h"

#include <absl/container/flat_hash_map.h>

#include <cstddef>
#include <functional>

namespace cl::jit
{
    class ControlFlowGraph;
    namespace regalloc
    {
        struct RegisterTransferPlan;
    }

    // Keys identify original CFG objects. Sequences borrow immutable
    // phase vectors owned by the schedule, independent of the allocator.
    class RegisterTransferSchedule
    {
    public:
        // Requires the unchanged MachineSSA graph used during scanning.
        static RegisterTransferSchedule
        attach_transfers(const ControlFlowGraph &graph,
                         regalloc::RegisterTransferPlan &&plan);

        size_t point_count() const
        {
            return instructions_.size() + exits_.size() + edges_.size();
        }

        // Splits after block parameters attach before the first instruction.
        TransferSequence entry(BlockId) const { return {}; }
        TransferSequence before(InstructionId id) const
        {
            return lookup(instructions_, id);
        }
        TransferSequence exit(BlockId block) const
        {
            return lookup(exits_, block);
        }
        TransferSequence edge(BlockEdgeId edge) const
        {
            return lookup(edges_, edge);
        }

    private:
        template <typename Id>
        static TransferSequence
        lookup(const absl::flat_hash_map<Id, ParallelTransfer> &points, Id id)
        {
            const auto it = points.find(id);
            if(it == points.end())
                return {};
            return {std::cref(it->second)};
        }

        absl::flat_hash_map<InstructionId, ParallelTransfer> instructions_;
        absl::flat_hash_map<BlockId, ParallelTransfer> exits_;
        absl::flat_hash_map<BlockEdgeId, ParallelTransfer> edges_;
    };

    static_assert(TransferSchedule<RegisterTransferSchedule>);
}  // namespace cl::jit

#endif  // CL_JIT_REGISTER_TRANSFER_SCHEDULE_H
