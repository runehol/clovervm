#ifndef CL_JIT_MATERIALIZER_RESOLVER_H
#define CL_JIT_MATERIALIZER_RESOLVER_H

#include "jit/materializer_composition.h"
#include "jit/transfer_copy.h"

#include <vector>

namespace cl::jit::materializer
{
    struct InsertedCopy
    {
        AllocationType type;
        CopyOperation operation;
    };

    using Copies = std::vector<InsertedCopy>;

    // Same input contract as compose_transfers. Preserve copy order across
    // types.
    Copies lower_transfers(const TransferSequence &phases);
}  // namespace cl::jit::materializer

#endif  // CL_JIT_MATERIALIZER_RESOLVER_H
