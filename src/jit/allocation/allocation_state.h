#ifndef CL_JIT_ALLOCATION_ALLOCATION_STATE_H
#define CL_JIT_ALLOCATION_ALLOCATION_STATE_H

#include "jit/allocation/occupancy.h"
#include "jit/allocation/overlap.h"
#include "jit/allocation/priority.h"
#include "jit/allocation/requirements.h"
#include "jit/allocation/spill_region.h"
#include "jit/physical_location.h"

#include <absl/container/inlined_vector.h>
#include <cassert>
#include <cstddef>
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
        EvictionPriority eviction_priority;
        AllocationPriority allocation_priority;
        bool splittable;
    };

    Slice make_slice(const AllocationTarget &target,
                     const PackedProblem &problem, BundleId id,
                     const SliceBounds &bounds);

    struct BundlePartition
    {
        absl::InlinedVector<SliceId, 1> slices;
    };

    struct PendingEntry
    {
        SliceId id;
        AllocationPriority allocation_priority;

        // The smallest ID wins a tie, independently of insertion order.
        friend bool operator<(const PendingEntry &a, const PendingEntry &b)
        {
            if(a.allocation_priority != b.allocation_priority)
                return a.allocation_priority < b.allocation_priority;
            return a.id > b.id;
        }
    };

    class PendingQueue
    {
    public:
        bool empty() const { return heap_.empty(); }
        size_t size() const { return heap_.size(); }
        SliceId top() const
        {
            assert(!empty());
            return heap_.front().id;
        }

        void reserve(size_t count) { heap_.reserve(count); }
        void push(PendingEntry entry);
        void remove(SliceId id);

    private:
        std::vector<PendingEntry> heap_;
    };

    struct ConflictMarks
    {
        uint32_t generation = 0;
        std::vector<uint32_t> stamps;

        void begin_decision(size_t slice_count);

        bool marked(SliceId id) const
        {
            assert(generation != 0 && id.value() < stamps.size());
            return stamps[id.value()] == generation;
        }

        bool mark(SliceId id)
        {
            if(marked(id))
                return false;
            stamps[id.value()] = generation;
            return true;
        }
    };

    struct ConflictSummary
    {
        size_t count;
        EvictionPriority maximum_eviction_priority;
    };

    // The candidate is eligible and has at least one conflicting owner.
    inline bool permits_eviction(PhysicalLocation location,
                                 EvictionPriority incoming_eviction_priority,
                                 const ConflictSummary &conflicts)
    {
        assert(conflicts.count != 0);
        if(location.is_stack() &&
           location.stack().kind() == StackLocationKind::SpillSlot)
            return false;
        return conflicts.maximum_eviction_priority < incoming_eviction_priority;
    }

    struct AllocationState
    {
        explicit AllocationState(int32_t spill_boundary)
            : spill_region(spill_boundary)
        {
        }

        SpillRegion spill_region;
        OccupancyTable occupancy;
        Occupancy occupancy_scratch;
        ConflictMarks conflict_marks;
        PendingQueue pending;
        std::vector<Slice> slices;
        std::vector<std::optional<PhysicalLocation>> slice_assignments;
        std::vector<BundlePartition> bundle_partitions;

        const Slice &slice(SliceId id) const { return slices[id.value()]; }

        // Lower bound by (begin_idx, incoming). A retired slice shares
        // this key with its leftmost descendant, so check the ID if needed.
        size_t partition_index(SliceId id) const;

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

        void enqueue(SliceId id)
        {
            assert(!slice_assignment(id));
            pending.push({id, slice(id).allocation_priority});
        }

        // Appends and enqueues an unassigned slice.
        // IDs survive growth, references into the vectors may not.
        // The caller inserts the new ID into the appropriate partition.
        SliceId add_slice(Slice slice);

        // Begin one generation per decision and summarize each distinct
        // storage location at most once. Each owner occupies one location.
        ConflictSummary summarize_conflicts(ConflictProbe probe);
    };

    // Requires a problem finalized with this target.
    AllocationState initial_allocation_state(const AllocationTarget &target,
                                             const PackedProblem &problem,
                                             int32_t spill_boundary);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_ALLOCATION_STATE_H
