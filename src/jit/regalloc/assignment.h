#ifndef CL_JIT_REGALLOC_ASSIGNMENT_H
#define CL_JIT_REGALLOC_ASSIGNMENT_H

#include "jit/regalloc/allocation_state.h"
#include "jit/regalloc/frequency.h"
#include "jit/register_allocation_error.h"
#include "util/result.h"

#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace cl::jit::regalloc
{
    // Owns the final partitions. Only IDs in those partitions are active.
    class RegisterAllocationResult
    {
    public:
        RegisterAllocationResult(RegisterAllocationResult &&) = default;
        RegisterAllocationResult &
        operator=(RegisterAllocationResult &&) = default;

        const BundlePartition &partition(BundleId id) const
        {
            return bundle_partitions_[id.value()];
        }

        const SliceBounds &bounds(SliceId id) const
        {
            return slices_[id.value()].bounds;
        }

        const SliceCoverage &coverage(SliceId id) const
        {
            return slices_[id.value()].coverage;
        }

        PhysicalLocation location(SliceId id) const
        {
            assert(slice_assignments_[id.value()]);
            return *slice_assignments_[id.value()];
        }

        PhysicalLocation location(BundleOccurrence ref) const;

        int32_t spill_boundary() const { return spill_boundary_; }
        uint32_t managed_frame_spill_extent() const;

    private:
        friend Result<RegisterAllocationResult, RegisterAllocationError>
        assign(const AllocationTarget &, const PackedProblem &,
               std::span<const Frequency>, AllocationState &&);

        explicit RegisterAllocationResult(AllocationState &&state)
            : slices_(std::move(state.slices)),
              slice_assignments_(std::move(state.slice_assignments)),
              bundle_partitions_(std::move(state.bundle_partitions)),
              spill_boundary_(state.spill_region.boundary())
        {
        }

        std::vector<Slice> slices_;
        std::vector<std::optional<PhysicalLocation>> slice_assignments_;
        std::vector<BundlePartition> bundle_partitions_;
        int32_t spill_boundary_;
    };

    // Run the strategy in place so the reference checker can inspect occupancy
    // and spill bookkeeping before the slice tables move into the result.
    [[nodiscard]] Result<void, RegisterAllocationError>
    run_strategy(const AllocationTarget &target, const PackedProblem &problem,
                 std::span<const Frequency> frequencies,
                 AllocationState &state);

    // On success consumes the slice tables. On failure leaves the working
    // state available for inspection.
    Result<RegisterAllocationResult, RegisterAllocationError>
    assign(const AllocationTarget &target, const PackedProblem &problem,
           std::span<const Frequency> frequencies, AllocationState &&state);

    Result<RegisterAllocationResult, RegisterAllocationError>
    assign(const AllocationTarget &target, const PackedProblem &problem,
           std::span<const Frequency> frequencies);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_ASSIGNMENT_H
