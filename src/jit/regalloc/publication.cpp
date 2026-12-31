#include "jit/regalloc/publication.h"

#include "jit/control_flow_graph.h"
#include "jit/regalloc/assignment.h"
#include "jit/regalloc/packing.h"
#include "jit/transfer_storage.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace cl::jit::regalloc
{
    namespace
    {
        struct SplitSource
        {
            Position position;
            PhysicalLocation location;
        };

        void publish_roots(std::span<const ReferenceMapSite> sites,
                           std::span<UnresolvedReferenceMap> maps,
                           const Bundle &bundle, const SliceCoverage &coverage,
                           PhysicalLocation location)
        {
            if(location.is_stack() &&
               location.stack().kind() == StackLocationKind::FrameHeader)
                return;

            // One definition must cover both Early and Late. Adjacent
            // intervals in a packed bundle may describe different values.
            for(IntervalIndex i = coverage.first_interval;
                i <= coverage.last_interval; ++i)
            {
                const Interval interval = coverage.interval(bundle, i);
                auto site = std::ranges::lower_bound(
                    sites, interval.start, {}, &ReferenceMapSite::position);
                while(site != sites.end() &&
                      late(site->position) < interval.stop)
                {
                    maps[site->id.value()].locations.push_back(location);
                    ++site;
                }
            }
        }

        template <typename Map>
        void add_transfer(Map &sets, typename Map::key_type key,
                          AllocationType type, PhysicalLocation source,
                          PhysicalLocation destination)
        {
            if(storage(type, source) != storage(type, destination))
                sets[key].push_back({type, source, destination});
        }
    }  // namespace

    RegisterTransferPlan
    publish_slices(const PackedProblem &problem,
                   const RegisterAllocationResult &assigned,
                   OccurrenceAssignments &locations,
                   std::span<const ReferenceMapSite> sites,
                   std::span<UnresolvedReferenceMap> maps)
    {
        assert(std::ranges::is_sorted(sites, {}, &ReferenceMapSite::position));
        size_t count = 0;
        for(const Bundle &bundle: problem.bundles)
            count += bundle.occurrences.size();

        RegisterTransferPlan transfers;
        assert(locations.empty());
        assert(std::ranges::all_of(sites, [maps](const ReferenceMapSite &site) {
            return site.position == early(site.position) &&
                   site.id.value() < maps.size();
        }));
        locations.reserve(count);
        for(size_t i = 0; i < problem.bundles.size(); ++i)
        {
            const BundleId bundle_id(static_cast<uint32_t>(i));
            const Bundle &bundle = problem.bundle(bundle_id);
            std::optional<SplitSource> source;
            for(SliceId id: assigned.partition(bundle_id).slices)
            {
                const SliceBounds &bounds = assigned.bounds(id);
                const PhysicalLocation location = assigned.location(id);
                // A transfer-only slice can carry a root without occurrences.
                if(!sites.empty() && bundle.type == AllocationType::GPR64Tagged)
                    publish_roots(sites, maps, bundle, assigned.coverage(id),
                                  location);

                for(OccurrenceIndex i = bounds.begin_idx; i < bounds.end_idx;
                    ++i)
                {
                    const OccurrenceAnchor anchor =
                        bundle.occurrences[i].anchor;
                    locations.emplace(anchor, location);
                    // Each binding is indexed at both ends. Publish it only
                    // from the argument, even when packing merged the ranges.
                    if(anchor.kind() != OccurrenceAnchor::Kind::EdgeArgument)
                        continue;
                    for(const IncidentConnection &binding:
                        bundle.incident(i, i + 1))
                    {
                        add_transfer(transfers.edges, anchor.edge_id(),
                                     bundle.type, location,
                                     assigned.location(binding.other));
                    }
                }

                // All receivers at P read its original source. An empty slice
                // can receive at P and then supply a later point Q.
                if(bounds.incoming)
                {
                    assert(source && source->position == *bounds.incoming);
                    add_transfer(transfers.splits, *bounds.incoming,
                                 bundle.type, source->location, location);
                }
                if(bounds.outgoing)
                    source = SplitSource{*bounds.outgoing, location};
            }
        }
        assert(locations.size() == count);
        return transfers;
    }

    RegisterAllocation publish(const ControlFlowGraph &graph,
                               const PackedProblem &problem,
                               const RegisterAllocationResult &assigned,
                               std::span<const ReferenceMapSite> sites,
                               FrameLayout frame_layout)
    {
        OccurrenceAssignments occurrences;
        std::vector<UnresolvedReferenceMap> maps(graph.reference_map_count());
        RegisterTransferPlan transfers =
            publish_slices(problem, assigned, occurrences, sites, maps);
        return {std::move(occurrences),
                RegisterTransferSchedule::attach_transfers(
                    graph, std::move(transfers)),
                std::move(maps), frame_layout};
    }
}  // namespace cl::jit::regalloc
