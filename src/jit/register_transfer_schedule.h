#ifndef CL_JIT_REGISTER_TRANSFER_SCHEDULE_H
#define CL_JIT_REGISTER_TRANSFER_SCHEDULE_H

#include "jit/transfer_schedule.h"

#include <absl/container/flat_hash_map.h>

#include <cstddef>

namespace cl::jit
{
    class ControlFlowGraph;
    namespace regalloc
    {
        struct RegisterTransferPlan;
    }

    // The legacy publisher still builds both phases in tests.
    class AllocationFrameLayout;
    class PreparedAllocationProblem;
    class RegisterAllocationResult;
    class TransferPoint;
    class PublishedAllocation;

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
            return entries_.size() + instructions_.size() + exits_.size() +
                   edges_.size();
        }

        TransferSequence entry(BlockId block) const
        {
            return lookup(entries_, block);
        }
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
        friend PublishedAllocation
        publish_allocation(const PreparedAllocationProblem &,
                           const RegisterAllocationResult &,
                           const AllocationFrameLayout &);

        struct Phases
        {
            ParallelTransfer regular;
            ParallelTransfer fixed_operand_copies;
        };

        Phases &phases_for(TransferPoint point);
        template <typename Id>
        static TransferSequence
        lookup(const absl::flat_hash_map<Id, Phases> &points, Id id)
        {
            TransferSequence sequence;
            if(auto it = points.find(id); it != points.end())
            {
                const Phases &phases = it->second;
                if(!phases.regular.empty())
                    sequence.emplace_back(phases.regular);
                if(!phases.fixed_operand_copies.empty())
                    sequence.emplace_back(phases.fixed_operand_copies);
            }
            return sequence;
        }

        absl::flat_hash_map<BlockId, Phases> entries_;
        absl::flat_hash_map<InstructionId, Phases> instructions_;
        absl::flat_hash_map<BlockId, Phases> exits_;
        absl::flat_hash_map<BlockEdgeId, Phases> edges_;
    };

    static_assert(TransferSchedule<RegisterTransferSchedule>);
}  // namespace cl::jit

#endif  // CL_JIT_REGISTER_TRANSFER_SCHEDULE_H
