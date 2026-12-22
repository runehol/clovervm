#ifndef CL_JIT_MATERIALIZER_COMPOSITION_H
#define CL_JIT_MATERIALIZER_COMPOSITION_H

#include "jit/transfer_schedule.h"

#include <vector>

namespace cl::jit::materializer
{
    // Requires a type-consistent sequence with unique destinations per
    // phase and identical or disjoint stack extents throughout.
    std::vector<Transfer> compose_transfers(const TransferSequence &phases);
}  // namespace cl::jit::materializer

#endif  // CL_JIT_MATERIALIZER_COMPOSITION_H
