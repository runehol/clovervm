#ifndef CL_ALLOCATOR_DIFFERENTIAL_PLACEMENT_H
#define CL_ALLOCATOR_DIFFERENTIAL_PLACEMENT_H

#include "jit/allocation/allocation_state.h"
#include "jit/transfer_storage.h"

#include <cstdint>
#include <optional>
#include <variant>

namespace cl::jit::allocation::differential
{
    struct SpillRequest
    {
        uint64_t size;
        uint64_t index;
    };

    using PlacementRequest =
        std::variant<PhysicalRegister, StackExtent, SpillRequest>;

    // Check the cell width before reducing it to a frame offset.
    std::optional<PhysicalLocation>
    fixed_location(AllocationType type, const PlacementRequest &request);

    // The slice index addresses the current partition, as in Lean.
    [[nodiscard]] bool try_place(const AllocationTarget &target,
                                 const PackedProblem &problem,
                                 AllocationState &state, BundleId bundle,
                                 uint64_t index, PlacementRequest request);
}  // namespace cl::jit::allocation::differential

#endif  // CL_ALLOCATOR_DIFFERENTIAL_PLACEMENT_H
