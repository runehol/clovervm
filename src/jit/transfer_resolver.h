#ifndef CL_JIT_TRANSFER_RESOLVER_H
#define CL_JIT_TRANSFER_RESOLVER_H

#include "jit/transfer_copy.h"
#include "jit/transfer_schedule.h"

#include <vector>

namespace cl::jit
{
    using InsertedCopy = CopyOperation;

    struct Copies
    {
        std::vector<InsertedCopy> gpr;
        std::vector<InsertedCopy> simd;

        bool empty() const { return gpr.empty() && simd.empty(); }
    };

    // Requires eight-byte transfers and a single class per stack slot
    // throughout the complete sequence.
    Copies lower_per_class(const TransferSequence &phases);
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_RESOLVER_H
