#ifndef CL_JIT_ALLOCATION_PUBLICATION_H
#define CL_JIT_ALLOCATION_PUBLICATION_H

#include "jit/regalloc/publication.h"
#include "jit/register_allocator.h"
#include "jit/transfer_schedule.h"

#include <absl/container/flat_hash_map.h>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    class AllocationFrameLayout
    {
    public:
        static Result<AllocationFrameLayout, RegisterAllocationError>
        create(const ControlFlowGraph &graph, uint32_t spill_slot_count);

        PhysicalLocation resolve(ProgramLocation location) const;
        uint32_t managed_frame_spill_extent() const
        {
            return spill_slot_count_;
        }

    private:
        AllocationFrameLayout(uint32_t ordinary_extent,
                              uint32_t spill_slot_count)
            : ordinary_extent_(ordinary_extent),
              spill_slot_count_(spill_slot_count)
        {
        }

        uint32_t ordinary_extent_;
        uint32_t spill_slot_count_;
    };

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

    class PublishedAllocation
    {
    public:
        const RegisterTransferSchedule &transfers() const { return transfers_; }
        const regalloc::OccurrenceAssignments &assignments() const &
        {
            return assignments_;
        }
        regalloc::OccurrenceAssignments take_occurrences() &&
        {
            return std::move(assignments_);
        }
        uint32_t managed_frame_spill_extent() const
        {
            return managed_frame_spill_extent_;
        }

    private:
        friend PublishedAllocation
        publish_allocation(const PreparedAllocationProblem &,
                           const RegisterAllocationResult &,
                           const AllocationFrameLayout &);

        PublishedAllocation(RegisterTransferSchedule transfers,
                            regalloc::OccurrenceAssignments assignments,
                            uint32_t spill_extent)
            : transfers_(std::move(transfers)),
              assignments_(std::move(assignments)),
              managed_frame_spill_extent_(spill_extent)
        {
        }

        RegisterTransferSchedule transfers_;
        regalloc::OccurrenceAssignments assignments_;
        uint32_t managed_frame_spill_extent_;
    };

    // The publication owns its tables and uses IDs from the original graph.
    Result<PublishedAllocation, RegisterAllocationError>
    allocate_registers(const ControlFlowGraph &graph,
                       const AllocationConstraints &constraints);

    PublishedAllocation
    publish_allocation(const PreparedAllocationProblem &problem,
                       const RegisterAllocationResult &allocation,
                       const AllocationFrameLayout &layout);

    // Check the storage and type preconditions for one uninterrupted
    // position, including the boundary between its two schedule points.
    void verify_transfer_sequence(const TransferSequence &first,
                                  const TransferSequence &second);

    // Check a publication against a verified native allocation and its original
    // CFG.
    void verify_published_allocation(const ControlFlowGraph &graph,
                                     const PreparedAllocationProblem &problem,
                                     const RegisterAllocationResult &allocation,
                                     const AllocationConstraints &constraints,
                                     const PublishedAllocation &published);
}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_PUBLICATION_H
