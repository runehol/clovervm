#include "jit/regalloc/allocation_state.h"

#include "jit/regalloc/assignment.h"
#include "jit/regalloc/split.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <variant>

namespace cl::jit::regalloc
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
        const SliceId first = probe.current.owner;
        assert(!conflict_marks.marked(first));
        conflict_marks.mark(first);
        ConflictSummary summary{1, slice(first).eviction_priority};
        while(const auto hit = probe.remaining.next())
        {
            if(!conflict_marks.mark(hit->owner))
                continue;
            ++summary.count;
            summary.maximum_eviction_priority =
                std::max(summary.maximum_eviction_priority,
                         slice(hit->owner).eviction_priority);
        }
        return summary;
    }

    namespace
    {
        AllocationPriority compute_allocation_priority(
            const Bundle &bundle, const SliceBounds &bounds,
            const SliceCoverage &coverage, const RequirementSummary &summary,
            EvictionRank rank)
        {
            if(rank == EvictionRank::UnsplittableFixed)
                return {AllocationGroup::Fixed, 0};
            const auto *req = std::get_if<LocationRequirement>(&summary);
            // A positive benefit can round down to zero in the eviction weight.
            if(req && req->kind() == LocationRequirement::Kind::AnyLocation &&
               register_benefit(bundle, bounds) == 0)
                return {AllocationGroup::Deferred, 0};
            return {AllocationGroup::Normal, coverage.length(bundle)};
        }
    }  // namespace

    Slice make_slice(const AllocationTarget &target,
                     const PackedProblem &problem, BundleId id,
                     const SliceBounds &bounds)
    {
        const Bundle &bundle = problem.bundle(id);
        const SliceCoverage coverage = slice_coverage(bundle, bounds);
        const bool splittable = find_cut(bundle, bounds).has_value();
        const RequirementSummary requirement =
            summarize(target, bundle, bounds);
        const EvictionPriority eviction_priority =
            compute_eviction_priority(bundle, bounds, coverage, splittable);
        const AllocationPriority allocation_priority =
            compute_allocation_priority(bundle, bounds, coverage, requirement,
                                        eviction_priority.rank);
        return {id,
                bounds,
                coverage,
                requirement,
                eviction_priority,
                allocation_priority,
                splittable};
    }

    size_t AllocationState::partition_index(SliceId id) const
    {
        const auto &ids = partition(slice(id).bundle).slices;
        // Equal starts imply an empty preceding slice, so incoming
        // points strictly increase within each group of equal starts.
        const auto key = [&](SliceId candidate) {
            const SliceBounds &b = slice(candidate).bounds;
            return std::pair{b.begin_idx, b.incoming};
        };
        return std::ranges::lower_bound(ids, key(id), {}, key) - ids.begin();
    }

    namespace
    {
        SliceId find_owning_slice(const std::vector<Slice> &slices,
                                  const BundlePartition &partition,
                                  OccurrenceIndex index)
        {
            const auto &ids = partition.slices;
            // The first exclusive end past the occurrence skips any empty
            // slices.
            const auto it =
                std::ranges::upper_bound(ids, index, {}, [&](SliceId id) {
                    return slices[id.value()].bounds.end_idx;
                });
            assert(it != ids.end());
            assert(slices[it->value()].bounds.begin_idx <= index);
            return *it;
        }
    }  // namespace

    SliceId AllocationState::owning_slice(BundleOccurrence ref) const
    {
        return find_owning_slice(slices, partition(ref.bundle), ref.index);
    }

    PhysicalLocation
    RegisterAllocationResult::location(BundleOccurrence ref) const
    {
        return location(
            find_owning_slice(slices_, partition(ref.bundle), ref.index));
    }

    SliceId AllocationState::add_slice(Slice slice)
    {
        assert(slices.size() == slice_assignments.size());
        assert(std::in_range<uint32_t>(slices.size()));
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
}  // namespace cl::jit::regalloc
