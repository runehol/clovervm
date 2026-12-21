#include "jit/transfer_composition.h"

#include <algorithm>

namespace cl::jit
{
    namespace
    {
        PhysicalLocation scheduled_origin(RegisterClass register_class,
                                          const TransferSequence &phases,
                                          PhysicalLocation location)
        {
            for(auto phase = phases.rbegin(); phase != phases.rend(); ++phase)
            {
                for(const Transfer &transfer: *phase)
                {
                    if(transfer.register_class == register_class &&
                       transfer.destination == location)
                    {
                        location = transfer.source;
                        // The source is read before any write in this phase.
                        break;
                    }
                }
            }
            return location;
        }
    }  // namespace

    std::vector<Transfer> compose_transfers(RegisterClass register_class,
                                            const TransferSequence &phases)
    {
        std::vector<Transfer> result;
        for(ParallelTransfer phase: phases)
        {
            for(const Transfer &transfer: phase)
            {
                if(transfer.register_class == register_class &&
                   std::ranges::find(result, transfer.destination,
                                     &Transfer::destination) == result.end())
                {
                    result.push_back(transfer);
                }
            }
        }

        // Like CloverJIT.composedAssignments, keep the first position even
        // when an intermediate phase restores the destination's initial value.
        for(Transfer &transfer: result)
        {
            transfer.source =
                scheduled_origin(register_class, phases, transfer.destination);
        }
        std::erase_if(result, [](const Transfer &transfer) {
            return transfer.source == transfer.destination;
        });
        return result;
    }
}  // namespace cl::jit
