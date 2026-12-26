#include "jit/regalloc/publication.h"

#include "jit/regalloc/allocation_state.h"
#include "jit/regalloc/packing.h"
#include "jit/transfer_storage.h"

#include <cassert>
#include <cstddef>
#include <optional>

namespace cl::jit::regalloc
{
    namespace
    {
        struct SplitSource
        {
            Position position;
            PhysicalLocation location;
        };

        template <typename Map>
        void add_transfer(Map &sets, typename Map::key_type key,
                          AllocationType type, PhysicalLocation source,
                          PhysicalLocation destination)
        {
            if(storage(type, source) != storage(type, destination))
                sets[key].push_back({type, source, destination});
        }
    }  // namespace

    RegisterAllocationPlan publish(const PackedProblem &problem,
                                   const AllocationState &state)
    {
        assert(state.pending.empty());
        size_t count = 0;
        for(const Bundle &bundle: problem.bundles)
            count += bundle.occurrences.size();

        RegisterAllocationPlan result;
        result.occurrence_assignments.reserve(count);
        for(const BundlePartition &partition: state.bundle_partitions)
        {
            std::optional<SplitSource> source;
            for(SliceId id: partition.slices)
            {
                const Slice &slice = state.slice(id);
                const Bundle &bundle = problem.bundle(slice.bundle);
                const SliceBounds &bounds = slice.bounds;
                const auto location = state.slice_assignment(id);
                assert(location);
                for(OccurrenceIndex i = bounds.begin_idx; i < bounds.end_idx;
                    ++i)
                {
                    const OccurrenceAnchor anchor =
                        bundle.occurrences[i].anchor;
                    result.occurrence_assignments.emplace(anchor, *location);
                    // Each binding is indexed at both ends. Publish it only
                    // from the argument, even when packing merged the ranges.
                    if(anchor.kind() != OccurrenceAnchor::Kind::EdgeArgument)
                        continue;
                    for(const IncidentConnection &binding:
                        bundle.incident(i, i + 1))
                    {
                        const SliceId parameter =
                            state.owning_slice(binding.other);
                        const auto destination =
                            state.slice_assignment(parameter);
                        assert(destination);
                        add_transfer(result.transfer_plan.edges,
                                     anchor.edge_id(), bundle.type, *location,
                                     *destination);
                    }
                }

                // All receivers at P read its original source. An empty slice
                // can receive at P and then supply a later point Q.
                if(bounds.incoming)
                {
                    assert(source && source->position == *bounds.incoming);
                    add_transfer(result.transfer_plan.splits, *bounds.incoming,
                                 bundle.type, source->location, *location);
                }
                if(bounds.outgoing)
                    source = SplitSource{*bounds.outgoing, *location};
            }
        }
        assert(result.occurrence_assignments.size() == count);
        return result;
    }
}  // namespace cl::jit::regalloc
