#ifndef CL_JIT_TRANSFER_SCHEDULE_H
#define CL_JIT_TRANSFER_SCHEDULE_H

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
        RegisterClass register_class;
        PhysicalLocation source;
        PhysicalLocation destination;

        friend bool operator==(const Transfer &, const Transfer &) = default;
    };

    // Destinations are unique within a phase. All uses of one frame offset
    // in an uninterrupted sequence must agree on its register class.
    using ParallelTransfer = std::span<const Transfer>;
    using TransferSequence = absl::InlinedVector<ParallelTransfer, 2>;

    // Queries return owned phase descriptors. The provider keeps the transfers
    // they reference alive and stable throughout materialization.
    // An absent point returns an empty sequence.
    template <typename Schedule, typename Sequence>
    concept TransferScheduleFor =
        requires(const Schedule &schedule, const Block *block, InstructionId id,
                 const BlockEdge *edge) {
            { schedule.entry(block) } -> std::same_as<Sequence>;
            { schedule.before(id) } -> std::same_as<Sequence>;
            { schedule.exit(block) } -> std::same_as<Sequence>;
            { schedule.edge(edge) } -> std::same_as<Sequence>;
        };

    template <typename Schedule>
    concept TransferSchedule = TransferScheduleFor<Schedule, TransferSequence>;
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_SCHEDULE_H
