#ifndef CL_JIT_MATERIALIZER_COMPOSITION_H
#define CL_JIT_MATERIALIZER_COMPOSITION_H

#include "jit/allocation_type.h"
#include "jit/physical_location.h"

#include <absl/container/inlined_vector.h>

#include <span>
#include <vector>

namespace cl::jit::materializer
{
    struct Transfer
    {
        AllocationType type;
        PhysicalLocation source;
        PhysicalLocation destination;
    };

    // The sequence owns its phase descriptors and borrows the transfers.
    using ParallelTransfer = std::span<const Transfer>;
    using TransferSequence = absl::InlinedVector<ParallelTransfer, 2>;

    // Requires a type-consistent sequence with unique destinations per
    // phase and identical or disjoint stack extents throughout.
    std::vector<Transfer> compose_transfers(const TransferSequence &phases);
}  // namespace cl::jit::materializer

#endif  // CL_JIT_MATERIALIZER_COMPOSITION_H
