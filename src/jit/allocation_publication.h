#ifndef CL_JIT_ALLOCATION_PUBLICATION_H
#define CL_JIT_ALLOCATION_PUBLICATION_H

#include "jit/register_allocator.h"
#include "jit/transfer_schedule.h"

#include <absl/container/flat_hash_map.h>

#include <array>
#include <cstdint>
#include <vector>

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

    // Keys borrow original CFG identities. Phase spans borrow immutable
    // transfer storage owned by the schedule, independent of the allocator.
    class ResolvedTransferSchedule
    {
    public:
        TransferSequence entry(const Block *block) const
        {
            return lookup(TransferPoint::block_entry(block));
        }
        TransferSequence before(InstructionId id) const
        {
            return lookup(TransferPoint::before_instruction(id));
        }
        TransferSequence exit(const Block *block) const
        {
            return lookup(TransferPoint::block_exit(block));
        }
        TransferSequence edge(const BlockEdge *edge) const
        {
            return lookup(TransferPoint::block_edge(edge));
        }

    private:
        friend ResolvedTransferSchedule
        publish_transfers(const PreparedAllocationProblem &,
                          const RegisterAllocationResult &,
                          const AllocationFrameLayout &);

        TransferSequence lookup(TransferPoint point) const;
        using Phases = std::array<std::vector<Transfer>, 2>;
        absl::flat_hash_map<TransferPoint, Phases> points_;
    };

    static_assert(TransferSchedule<ResolvedTransferSchedule>);

    ResolvedTransferSchedule
    publish_transfers(const PreparedAllocationProblem &problem,
                      const RegisterAllocationResult &allocation,
                      const AllocationFrameLayout &layout);
}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_PUBLICATION_H
