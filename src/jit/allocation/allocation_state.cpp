#include "jit/allocation/allocation_state.h"

#include "jit/allocation/split.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit::allocation
{
    void ConflictMarks::begin_decision(size_t slice_count)
    {
        stamps.resize(slice_count, 0);
        if(++generation == 0)
        {
            std::ranges::fill(stamps, 0);
            generation = 1;
        }
    }

    ConflictSummary AllocationState::summarize_conflicts(ConflictProbe probe)
    {
        const SliceId first = probe.first.owner;
        assert(!conflict_marks.marked(first));
        conflict_marks.mark(first);
        ConflictSummary summary{1, slice(first).priority};
        while(const auto hit = probe.remaining.next())
        {
            if(!conflict_marks.mark(hit->owner))
                continue;
            ++summary.count;
            summary.maximum =
                std::max(summary.maximum, slice(hit->owner).priority);
        }
        return summary;
    }

    Slice make_slice(const AllocationTarget &target,
                     const PackedProblem &problem, BundleId id,
                     const SliceBounds &bounds)
    {
        const Bundle &bundle = problem.bundle(id);
        const SliceCoverage coverage = slice_coverage(bundle, bounds);
        const bool splittable = find_cut(bundle, bounds).has_value();
        const RequirementSummary requirement =
            summarize(target, bundle, bounds);
        const EvictionPriority priority =
            eviction_priority(bundle, bounds, coverage, splittable);
        return {id, bounds, coverage, requirement, priority, splittable};
    }

    SliceId AllocationState::owning_slice(BundleOccurrence ref) const
    {
        const auto &ids = partition(ref.bundle).slices;
        // The first exclusive end past the occurrence skips any empty slices.
        const auto it =
            std::ranges::upper_bound(ids, ref.index, {}, [&](SliceId id) {
                return slice(id).bounds.end_idx;
            });
        assert(it != ids.end());
        assert(slice(*it).bounds.begin_idx <= ref.index);
        return *it;
    }

    SliceId AllocationState::add_slice(Slice slice)
    {
        assert(slices.size() == slice_assignments.size());
        if(!std::in_range<uint32_t>(slices.size()))
            fatal("JIT slice ID overflow");
        const SliceId id(static_cast<uint32_t>(slices.size()));
        slices.push_back(std::move(slice));
        slice_assignments.push_back(std::nullopt);
        return id;
    }

    AllocationState initial_allocation_state(const AllocationTarget &target,
                                             const PackedProblem &problem,
                                             int32_t spill_boundary)
    {
        AllocationState state(spill_boundary);
        const size_t count = problem.bundles.size();
        state.slices.reserve(count);
        state.slice_assignments.reserve(count);
        state.bundle_partitions.resize(count);
        for(size_t i = 0; i < count; ++i)
        {
            // Packing bounds bundle IDs and finalization checks occurrence
            // counts.
            const BundleId id(static_cast<uint32_t>(i));
            const auto end = static_cast<OccurrenceIndex>(
                problem.bundle(id).occurrences.size());
            const SliceBounds bounds{0, end, std::nullopt, std::nullopt};
            const SliceId slice =
                state.add_slice(make_slice(target, problem, id, bounds));
            state.partition(id).slices.push_back(slice);
        }
        return state;
    }
}  // namespace cl::jit::allocation
