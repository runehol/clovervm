#include "jit/allocation/publication.h"

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/packing.h"
#include "jit/transfer_storage.h"

#include <cassert>
#include <cstddef>
#include <optional>

namespace cl::jit::allocation::detail
{
    namespace
    {
        struct SplitSource
        {
            Position position;
            PhysicalLocation location;
        };

        template <typename Key>
        void add_transfer(absl::flat_hash_map<Key, std::vector<Transfer>> &sets,
                          Key key, AllocationType type, PhysicalLocation source,
                          PhysicalLocation destination)
        {
            if(storage(type, source) != storage(type, destination))
                sets[key].push_back({type, source, destination});
        }
    }  // namespace

    Publication publish(const PackedProblem &problem,
                        const AllocationState &state)
    {
        assert(state.pending.empty());
        size_t count = 0;
        for(const Bundle &bundle: problem.bundles)
            count += bundle.occurrences.size();

        Publication result;
        result.assignments.reserve(count);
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
                    result.assignments.emplace(bundle.occurrences[i].anchor,
                                               *location);

                // All receivers at P read its original source. An empty slice
                // can receive at P and then supply a later point Q.
                if(bounds.incoming)
                {
                    assert(source && source->position == *bounds.incoming);
                    add_transfer(result.splits, *bounds.incoming, bundle.type,
                                 source->location, *location);
                }
                if(bounds.outgoing)
                    source = SplitSource{*bounds.outgoing, *location};
            }
        }
        assert(result.assignments.size() == count);
        return result;
    }
}  // namespace cl::jit::allocation::detail
