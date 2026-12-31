#include "format.h"

#include "jit/regalloc/assignment.h"
#include "jit/regalloc/publication.h"
#include "jit/regalloc/split.h"

#include <absl/container/flat_hash_map.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
    using namespace cl::jit::regalloc;
    using Json = nlohmann::json;

    void verify_connections(const LiveRangeScan &scan,
                            const PackedProblem &packed)
    {
        using Neighbor = std::pair<OccurrenceAnchor, uint64_t>;
        absl::flat_hash_map<OccurrenceAnchor, std::vector<Neighbor>> expected;
        for(const auto &[source, destination, frequency]: scan.connections)
        {
            const auto from = scan.occurrence(source).anchor;
            const auto to = scan.occurrence(destination).anchor;
            expected[from].emplace_back(to, frequency);
            expected[to].emplace_back(from, frequency);
        }
        for(const Bundle &bundle: packed.bundles)
        {
            const auto &offsets = bundle.connection_offsets;
            if(offsets.size() != bundle.occurrences.size() + 1 ||
               offsets.front() != 0 ||
               offsets.back() != bundle.connections.size() ||
               !std::ranges::is_sorted(offsets))
                throw std::logic_error("invalid connection offsets");
            for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
            {
                const auto here = bundle.occurrences[i].anchor;
                const auto row = bundle.incident(i, i + 1);
                const auto it = expected.find(here);
                if(it == expected.end() && row.empty())
                    continue;
                if(it == expected.end() || row.size() != it->second.size())
                    throw std::logic_error("packing changed connection count");
                for(size_t k = 0; k < row.size(); ++k)
                {
                    const auto [other, frequency] = row[k];
                    const auto &occurrences =
                        packed.bundles.at(other.bundle.value()).occurrences;
                    if(Neighbor{occurrences.at(other.index).anchor,
                                frequency} != it->second[k])
                        throw std::logic_error("packing changed connection");
                }
                expected.erase(it);
            }
        }
        if(!expected.empty())
            throw std::logic_error("packing lost connection endpoints");
    }

    struct UsedSpills
    {
        bool unsupported_width = false;
        size_t count = 0;
    };

    Json inspect_slice(const differential::Problem &problem,
                       const SpillRegion &spills, const Bundle &bundle,
                       const Slice &slice,
                       std::optional<cl::jit::PhysicalLocation> location,
                       UsedSpills &used)
    {
        const auto &view = slice.coverage;
        if(view.first_interval > view.last_interval ||
           view.last_interval >= bundle.coverage.size())
            throw std::logic_error("invalid slice coverage indices");
        Json coverage = Json::array();
        for(IntervalIndex i = view.first_interval; i <= view.last_interval; ++i)
        {
            const Interval interval = view.interval(bundle, i);
            coverage.push_back({interval.start, interval.stop});
        }

        const auto &bounds = slice.bounds;
        Json result = {
            {"begin", bounds.begin_idx},
            {"end", bounds.end_idx},
            {"incoming", nullptr},
            {"outgoing", nullptr},
            {"coverage", std::move(coverage)},
            {"location", nullptr},
            {"splittable", slice.splittable},
            {"rank", static_cast<uint8_t>(slice.eviction_priority.rank)},
            {"weight", slice.eviction_priority.weight},
            {"first_incompatible", nullptr}};
        if(bounds.incoming)
            result["incoming"] = *bounds.incoming;
        if(bounds.outgoing)
            result["outgoing"] = *bounds.outgoing;
        if(location)
        {
            if(location->is_stack() &&
               location->stack().kind() ==
                   cl::jit::StackLocationKind::SpillSlot)
            {
                size_t i = 0;
                while(i < spills.count(bundle.type) &&
                      spills.slot(bundle.type, i) != *location)
                    ++i;
                if(i == spills.count(bundle.type))
                    throw std::logic_error("unknown spill slot");
                if(cl::jit::byte_width(bundle.type) != 8)
                    used.unsupported_width = true;
                else
                    used.count = std::max(used.count, i + 1);
                result["location"] = {
                    {"spill", i}, {"size", cl::jit::byte_width(bundle.type)}};
            }
            else
                result["location"] = differential::encode_location(
                    problem.fixed_cells, bundle.type, *location);
        }

        if(const auto *conflict = std::get_if<Incompatible>(&slice.requirement))
        {
            result["requirement"] = "incompatible";
            result["first_incompatible"] = conflict->index;
        }
        else
        {
            const auto &req = std::get<LocationRequirement>(slice.requirement);
            if(const auto *fixed = req.fixed_location_if())
                result["requirement"] = differential::encode_location(
                    problem.fixed_cells, bundle.type, *fixed);
            else
                result["requirement"] =
                    req.kind() == LocationRequirement::Kind::AnyRegister
                        ? "any_register"
                        : "any_location";
        }
        return result;
    }

    Json encode_publication(const LiveRangeScan &scan,
                            const OccurrenceAssignments &locations,
                            const RegisterTransferPlan &plan,
                            const std::vector<cl::jit::StackExtent> &cells)
    {
        Json occurrences = Json::array();
        for(const LiveRange &range: scan.live_ranges)
            for(const Occurrence &o: range.occurrences)
                occurrences.push_back(
                    {differential::encode_anchor(o.anchor),
                     differential::encode_location(cells, range.type,
                                                   locations.at(o.anchor))});
        if(occurrences.size() != locations.size())
            throw std::logic_error("unexpected published occurrence");

        const auto moves = [&](const cl::jit::ParallelTransfer &transfers) {
            Json result = Json::array();
            for(const cl::jit::Transfer &move: transfers)
                result.push_back({differential::encode_location(
                                      cells, move.type, move.destination),
                                  differential::encode_location(
                                      cells, move.type, move.source)});
            return result;
        };
        Json splits = Json::array();
        for(const auto &[position, transfers]: plan.splits)
            splits.push_back(
                {{"position", position}, {"moves", moves(transfers)}});
        Json edges = Json::array();
        for(const auto &[edge, transfers]: plan.edges)
            edges.push_back(
                {{"edge", edge.value()}, {"moves", moves(transfers)}});
        return {{"occurrences", std::move(occurrences)},
                {"splits", std::move(splits)},
                {"edges", std::move(edges)}};
    }

    void report_publication(Json &report, const differential::Problem &problem,
                            AllocationState &&state, UsedSpills used)
    {
        if(used.unsupported_width)
        {
            report["publication_error"] = "unsupported_spill_width";
            return;
        }

        std::vector<cl::jit::StackExtent> cells = problem.fixed_cells;
        for(size_t i = 0; i < used.count; ++i)
        {
            // All eight-byte accesses share the same spill indices.
            const auto slot =
                state.spill_region.slot(cl::jit::AllocationType::GPR64Raw, i);
            cells.push_back({slot.stack(), 8});
        }
        // All active slices already have locations. The strategy starts with
        // an empty queue and returns the result without taking another step.
        auto result = assign(problem.target, problem.packed,
                             problem.frequencies, std::move(state));
        if(!result)
            throw std::logic_error("completed fixture failed to publish");
        OccurrenceAssignments locations;
        const RegisterTransferPlan transfers =
            publish_slices(problem.packed, *result, locations);
        report["publication"] =
            encode_publication(problem.scan, locations, transfers, cells);
    }

    bool apply_action(const differential::Problem &problem,
                      AllocationState &state,
                      const differential::Action &action)
    {
        const auto &packed = problem.packed;
        const auto &target = problem.target;
        if(const auto *request =
               std::get_if<differential::PlacementRequest>(&action.operation))
            return differential::try_place(target, packed, state, action.bundle,
                                           action.slice, *request);

        const auto &op = std::get<differential::SplitAction>(action.operation);
        const auto &ids = state.partition(action.bundle).slices;
        if(action.slice >= ids.size() ||
           !std::in_range<OccurrenceIndex>(op.index))
            return false;
        const SliceId parent = ids[action.slice];
        const Cut cut{static_cast<OccurrenceIndex>(op.index), op.transfer};
        if(!can_split(packed, state, parent, cut))
            return false;
        split(target, packed, state, parent, cut);
        return true;
    }

    Json inspect(const differential::Problem &problem)
    {
        const auto &scan = problem.scan;
        const PackedProblem &packed = problem.packed;
        verify_connections(scan, packed);
        AllocationState state =
            initial_allocation_state(problem.target, packed, 0);
        const size_t count = packed.bundles.size();
        if(state.bundle_partitions.size() != count ||
           state.slices.size() != count ||
           state.slice_assignments.size() != count)
            throw std::logic_error("incorrect initial allocation state size");
        Json bundles = Json::array();
        for(size_t index = 0; index < count; ++index)
        {
            const BundleId id(static_cast<uint32_t>(index));
            const Bundle &bundle = packed.bundle(id);
            Json anchors = Json::array();
            IntervalIndex definitions = 0;
            for(OccurrenceIndex i = 0; i < bundle.occurrences.size(); ++i)
            {
                const Occurrence &o = bundle.occurrences[i];
                if(o.kind == OccurrenceKind::Def)
                    ++definitions;
                if(definitions == 0 ||
                   bundle.interval_by_occurrence.at(i) != definitions - 1)
                    throw std::logic_error("incorrect occurrence interval");
                anchors.push_back(differential::encode_anchor(o.anchor));
            }
            if(definitions != bundle.coverage.size() ||
               bundle.interval_by_occurrence.size() !=
                   bundle.occurrences.size())
                throw std::logic_error("incorrect bundle coverage table size");
            bundles.push_back(
                {{"type", differential::type_name(bundle.type).name},
                 {"anchors", std::move(anchors)}});
            if(state.partition(id).slices.size() != 1)
                throw std::logic_error("expected one initial slice per bundle");
        }

        Json accepted = Json::array();
        for(const auto &action: problem.actions)
            accepted.push_back(apply_action(problem, state, action));

        bool complete = true;
        UsedSpills used;
        Json bundle_partitions = Json::array();
        for(size_t index = 0; index < count; ++index)
        {
            const BundleId id(static_cast<uint32_t>(index));
            Json slices = Json::array();
            for(SliceId sid: state.partition(id).slices)
            {
                const Slice &slice = state.slices.at(sid.value());
                if(slice.bundle != id)
                    throw std::logic_error("slice belongs to another bundle");
                const auto location = state.slice_assignment(sid);
                if(!location)
                    complete = false;
                slices.push_back(inspect_slice(problem, state.spill_region,
                                               packed.bundle(id), slice,
                                               location, used));
            }
            bundle_partitions.push_back(std::move(slices));
        }
        Json report = {{"feasible", feasible(problem.target, scan)},
                       {"accepted", std::move(accepted)},
                       {"assignment", std::move(bundle_partitions)},
                       {"bundles", std::move(bundles)}};
        if(complete)
            report_publication(report, problem, std::move(state), used);
        return report;
    }
}  // namespace

int main(int argc, char **argv)
{
    using namespace cl::jit::regalloc::differential;
    try
    {
        if(argc != 2)
            throw std::runtime_error("expected one allocation problem file");
        std::ifstream file(argv[1], std::ios::binary);
        if(!file)
            throw std::runtime_error("cannot open input file");
        std::string text;
        char buffer[8192];
        while(file.read(buffer, sizeof(buffer)) || file.gcount())
            text.append(buffer, static_cast<size_t>(file.gcount()));
        if(file.bad() || !file.eof())
            throw std::runtime_error("cannot read input file");

        const Problem problem = parse_problem(text);
        std::cout << inspect(problem) << std::endl;
        if(!std::cout)
            throw std::runtime_error("cannot write result");
        return 0;
    }
    catch(const FormatError &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 1;
    }
    catch(const std::exception &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 2;
    }
}
