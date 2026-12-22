#ifndef CL_JIT_TRANSFER_COMPOSITION_H
#define CL_JIT_TRANSFER_COMPOSITION_H

#include "jit/transfer_schedule.h"

#include <vector>

namespace cl::jit
{
    // One simultaneous phase in first-destination order, omitting identities.
    std::vector<Transfer> compose_transfers(RegisterClass cls,
                                            const TransferSequence &phases);
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_COMPOSITION_H
