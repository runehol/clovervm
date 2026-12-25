#include "format.h"

#include "jit/allocation/allocation_state.h"
#include "jit/allocation/split.h"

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
    using cl::jit::AllocationType;
    using namespace cl::jit::allocation;
    using Json = nlohmann::json;

    Json anchor(OccurrenceAnchor a)
    {
        using enum OccurrenceAnchor::Kind;
        switch(a.kind())
        {
            case Operand:
                return {"operand", a.instruction_id().value(), a.index()};
            case Result:
                return {"result", a.instruction_id().value()};
            case Temporary:
                return {"temporary", a.instruction_id().value(), a.index()};
            case Clobber:
                return {"clobber", a.instruction_id().value(), a.index()};
            case EdgeArgument:
                return {"edge_argument", a.edge_id().value(), a.index()};
        }
        throw std::logic_error("unknown packed occurrence anchor");
    }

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

    std::string physical(const differential::Problem &problem,
                         AllocationType type,
                         cl::jit::PhysicalLocation location)
    {
        const std::string prefix(1, differential::type_name(type).prefix);
        const auto storage = cl::jit::storage(type, location);
        if(location.is_register())
            return prefix + std::to_string(location.reg().number());

        // Multiple fixture indices can denote the same physical extent.
        const auto &cells = problem.fixed_cells;
        const auto it =
            std::ranges::find(cells, std::get<cl::jit::StackExtent>(storage));
        if(it == cells.end())
            throw std::logic_error("unknown fixed stack extent");
        return prefix + "stack" + std::to_string(it - cells.begin());
    }

    Json inspect_slice(const differential::Problem &problem,
                       const SpillRegion &spills, const Bundle &bundle,
                       const Slice &slice,
                       std::optional<cl::jit::PhysicalLocation> location)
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
                result["location"] = {
                    {"spill", i}, {"size", cl::jit::byte_width(bundle.type)}};
            }
            else
                result["location"] = physical(problem, bundle.type, *location);
        }

        if(const auto *conflict = std::get_if<Incompatible>(&slice.requirement))
        {
            result["requirement"] = "incompatible";
            result["first_incompatible"] = conflict->index;
        }
        else
        {
            const auto &req = std::get<LocationRequirement>(slice.requirement);
            if(const auto *fixed = std::get_if<FixedLocation>(&req))
                result["requirement"] =
                    physical(problem, bundle.type, fixed->location);
            else
                result["requirement"] = std::holds_alternative<AnyRegister>(req)
                                            ? "any_register"
                                            : "any_location";
        }
        return result;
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
        // Fixture offsets are checked int32 displacements. Reserve all fixed
        // cells, including any that the scan does not reference.
        int32_t boundary = 0;
        for(const auto &cell: problem.fixed_cells)
            boundary =
                std::min(boundary, static_cast<int32_t>(cell.byte_offset));
        AllocationState state =
            initial_allocation_state(problem.target, packed, boundary);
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
                anchors.push_back(anchor(o.anchor));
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

        Json assignment = Json::array();
        for(size_t index = 0; index < count; ++index)
        {
            const BundleId id(static_cast<uint32_t>(index));
            Json slices = Json::array();
            for(SliceId sid: state.partition(id).slices)
            {
                const Slice &slice = state.slices.at(sid.value());
                if(slice.bundle != id)
                    throw std::logic_error("slice belongs to another bundle");
                slices.push_back(inspect_slice(problem, state.spill_region,
                                               packed.bundle(id), slice,
                                               state.slice_assignment(sid)));
            }
            assignment.push_back(std::move(slices));
        }
        return {{"feasible", feasible(problem.target, scan)},
                {"accepted", std::move(accepted)},
                {"assignment", std::move(assignment)},
                {"bundles", std::move(bundles)}};
    }
}  // namespace

int main(int argc, char **argv)
{
    using namespace cl::jit::allocation::differential;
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
