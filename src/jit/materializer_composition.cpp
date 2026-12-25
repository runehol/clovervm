#include "jit/materializer_composition.h"

#include "jit/transfer_storage.h"

#include <algorithm>

namespace cl::jit::materializer
{
    namespace
    {
        Storage destination_storage(const Transfer &transfer)
        {
            return storage(transfer.type, transfer.destination);
        }

        PhysicalLocation typed_origin(const TransferSequence &phases,
                                      AllocationType type,
                                      PhysicalLocation location)
        {
            for(auto phase = phases.rbegin(); phase != phases.rend(); ++phase)
            {
                const Storage key = storage(type, location);
                for(const Transfer &transfer: phase->get())
                {
                    if(transfer.type == type &&
                       destination_storage(transfer) == key)
                    {
                        location = transfer.source;
                        // Every source refers to the state before this phase.
                        break;
                    }
                }
            }
            return location;
        }
    }  // namespace

    ParallelTransfer compose_transfers(const TransferSequence &phases)
    {
        ParallelTransfer result;
        for(const ParallelTransfer &phase: phases)
        {
            for(const Transfer &transfer: phase)
            {
                auto writer = std::ranges::find(
                    result, destination_storage(transfer), destination_storage);
                if(writer == result.end())
                {
                    result.push_back(transfer);
                }
                else
                {
                    // Keep the first position but the last writer's type and
                    // access.
                    *writer = transfer;
                }
            }
        }

        for(Transfer &transfer: result)
        {
            transfer.source =
                typed_origin(phases, transfer.type, transfer.destination);
        }
        std::erase_if(result, [](const Transfer &transfer) {
            return storage(transfer.type, transfer.source) ==
                   destination_storage(transfer);
        });
        return result;
    }
}  // namespace cl::jit::materializer
