#ifndef CL_JIT_TRANSFER_SCHEDULE_H
#define CL_JIT_TRANSFER_SCHEDULE_H

#include "jit/allocation_type.h"
#include "jit/instruction.h"
#include "jit/physical_location.h"

#include <absl/container/inlined_vector.h>

#include <concepts>
#include <span>

namespace cl::jit
{
    class Block;

    struct Transfer
    {
        AllocationType type;
        PhysicalLocation source;
        PhysicalLocation destination;

        friend bool operator==(const Transfer &, const Transfer &) = default;
    };

    // Destinations are unique by storage within a phase. The sequence
    // owns its phase descriptors and borrows the transfers.
    using ParallelTransfer = std::span<const Transfer>;
    using TransferSequence = absl::InlinedVector<ParallelTransfer, 2>;

    // Queries return owned phase descriptors. The provider keeps the transfers
    // they reference alive and stable throughout materialization.
    // An absent point returns an empty sequence.
    template <typename Schedule>
    concept TransferSchedule =
        requires(const Schedule &schedule, const Block *block, InstructionId id,
                 const BlockEdge *edge) {
            { schedule.entry(block) } -> std::same_as<TransferSequence>;
            { schedule.before(id) } -> std::same_as<TransferSequence>;
            { schedule.exit(block) } -> std::same_as<TransferSequence>;
            { schedule.edge(edge) } -> std::same_as<TransferSequence>;
        };
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_SCHEDULE_H
