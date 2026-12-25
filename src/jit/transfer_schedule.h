#ifndef CL_JIT_TRANSFER_SCHEDULE_H
#define CL_JIT_TRANSFER_SCHEDULE_H

#include "jit/allocation_type.h"
#include "jit/instruction.h"
#include "jit/physical_location.h"

#include <absl/container/inlined_vector.h>

#include <concepts>
#include <functional>
#include <vector>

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

    // Destinations are unique by storage within a parallel phase.
    using ParallelTransfer = std::vector<Transfer>;
    using TransferSequence =
        absl::InlinedVector<std::reference_wrapper<const ParallelTransfer>, 2>;

    // Queries return ordered references by value. The provider keeps the
    // phase vectors alive, immutable and at stable addresses throughout
    // materialization. An absent point returns an empty sequence.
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
