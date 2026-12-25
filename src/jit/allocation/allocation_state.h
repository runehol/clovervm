#ifndef CL_JIT_ALLOCATION_ALLOCATION_STATE_H
#define CL_JIT_ALLOCATION_ALLOCATION_STATE_H

#include "jit/allocation/occupancy.h"
#include "jit/allocation/priority.h"
#include "jit/allocation/requirements.h"
#include "jit/allocation/spill_region.h"
#include "jit/physical_location.h"

#include <absl/container/inlined_vector.h>
#include <cstdint>
#include <optional>
#include <vector>

namespace cl::jit::allocation
{
    // Immutable after creation. The packed problem owns the underlying tables.
    struct Slice
    {
        BundleId bundle;
        SliceBounds bounds;
        SliceCoverage coverage;
        RequirementSummary requirement;
        EvictionPriority priority;
        bool splittable;
    };

    Slice make_slice(const AllocationTarget &target,
                     const PackedProblem &problem, BundleId id,
                     const SliceBounds &bounds);

    struct BundlePartition
    {
        absl::InlinedVector<SliceId, 1> slices;
    };

    struct AllocationState
    {
        explicit AllocationState(int32_t spill_boundary)
            : spill_region(spill_boundary)
        {
        }

        SpillRegion spill_region;
        OccupancyTable occupancy;
        std::vector<Slice> slices;
        std::vector<std::optional<PhysicalLocation>> slice_assignments;
        std::vector<BundlePartition> bundle_partitions;

        const Slice &slice(SliceId id) const { return slices[id.value()]; }

        // Requires a valid occurrence in the packed problem.
        SliceId owning_slice(BundleOccurrence ref) const;

        std::optional<PhysicalLocation> slice_assignment(SliceId id) const
        {
            return slice_assignments[id.value()];
        }

        BundlePartition &partition(BundleId id)
        {
            return bundle_partitions[id.value()];
        }

        const BundlePartition &partition(BundleId id) const
        {
            return bundle_partitions[id.value()];
        }

        // IDs survive growth, references into the vectors may not.
        // The caller inserts the new ID into the appropriate partition.
        SliceId add_slice(Slice slice);
    };

    // Requires a problem finalized with this target.
    AllocationState initial_allocation_state(const AllocationTarget &target,
                                             const PackedProblem &problem,
                                             int32_t spill_boundary);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_ALLOCATION_STATE_H
