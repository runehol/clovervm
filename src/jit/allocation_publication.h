#ifndef CL_JIT_ALLOCATION_PUBLICATION_H
#define CL_JIT_ALLOCATION_PUBLICATION_H

#include "jit/regalloc/publication.h"
#include "jit/register_allocator.h"
#include "jit/register_transfer_schedule.h"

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

    // Check a publication against a verified native allocation and its original
    // CFG.
    void verify_published_allocation(const ControlFlowGraph &graph,
                                     const PreparedAllocationProblem &problem,
                                     const RegisterAllocationResult &allocation,
                                     const AllocationConstraints &constraints,
                                     const PublishedAllocation &published);
}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_PUBLICATION_H
