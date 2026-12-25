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

namespace
{
    using cl::jit::AllocationType;
    using namespace cl::jit::allocation;
    using Json = nlohmann::json;

    std::pair<const char *, const char *> type_name(AllocationType type)
    {
        using enum AllocationType;
        switch(type)
        {
            case GPR32:
                return {"gpr32", "w"};
            case GPR64:
                return {"gpr64", "x"};
            case TaggedGPR64:
                return {"tagged_gpr64", "t"};
            case SIMD64:
                return {"simd64", "d"};
            case SIMD128:
                return {"simd128", "q"};
        }
        throw std::logic_error("unknown packed allocation type");
    }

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
        if(scan.connections.size() != packed.connections.size())
            throw std::logic_error("packing changed connection count");
        const auto resolved = [&](BundleOccurrence ref) {
            return packed.bundles.at(ref.bundle.value())
                .occurrences.at(ref.index)
                .anchor;
        };
        for(size_t i = 0; i < scan.connections.size(); ++i)
        {
            const auto &before = scan.connections[i];
            const auto &after = packed.connections[i];
            if(scan.occurrence(before.source).anchor !=
                   resolved(after.source) ||
               scan.occurrence(before.destination).anchor !=
                   resolved(after.destination))
                throw std::logic_error("packing changed connection " +
                                       std::to_string(i));
        }
    }

    std::string physical(const differential::Problem &problem,
                         AllocationType type,
                         cl::jit::PhysicalLocation location)
    {
        const std::string prefix = type_name(type).second;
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
                       const Bundle &bundle, const Slice &slice,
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
        Json result = {{"begin", bounds.begin_idx},
                       {"end", bounds.end_idx},
                       {"incoming", nullptr},
                       {"outgoing", nullptr},
                       {"coverage", std::move(coverage)},
                       {"location", nullptr},
                       {"splittable", slice.splittable},
                       {"rank", static_cast<uint8_t>(slice.priority.rank)},
                       {"weight", slice.priority.weight},
                       {"first_incompatible", nullptr}};
        if(bounds.incoming)
            result["incoming"] = *bounds.incoming;
        if(bounds.outgoing)
            result["outgoing"] = *bounds.outgoing;
        if(location)
            result["location"] = physical(problem, bundle.type, *location);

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

    bool apply_split(const cl::jit::AllocationTarget &target,
                     const PackedProblem &packed, AllocationState &state,
                     BundleId bundle, const differential::SplitAction &action)
    {
        const auto &ids = state.partition(bundle).slices;
        if(action.slice >= ids.size() ||
           !std::in_range<OccurrenceIndex>(action.index))
            return false;
        const SliceId parent = ids[action.slice];
        const Cut cut{static_cast<OccurrenceIndex>(action.index),
                      action.transfer};
        if(!can_split(packed, state, parent, cut))
            return false;
        split(target, packed, state, parent, cut);
        return true;
    }

    Json inspect(const differential::Problem &problem)
    {
        const auto &scan = problem.scan;
        const PackedProblem packed =
            finalize(problem.target, scan, pack(scan), problem.frequencies);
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
        absl::flat_hash_map<OccurrenceAnchor, BundleId> by_anchor;
        for(size_t index = 0; index < count; ++index)
        {
            const BundleId id(static_cast<uint32_t>(index));
            const Bundle &bundle = packed.bundle(id);
            if(!by_anchor.emplace(bundle.occurrences.at(0).anchor, id).second)
                throw std::logic_error("duplicate bundle anchor");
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
            bundles.push_back({{"type", type_name(bundle.type).first},
                               {"anchors", std::move(anchors)}});
            if(state.partition(id).slices.size() != 1)
                throw std::logic_error("expected one initial slice per bundle");
        }

        Json accepted = Json::array();
        for(const auto &action: problem.actions)
        {
            const auto it = by_anchor.find(action.bundle);
            if(it == by_anchor.end())
                throw differential::FormatError("unknown bundle");
            accepted.push_back(
                apply_split(problem.target, packed, state, it->second, action));
        }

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
                slices.push_back(inspect_slice(problem, packed.bundle(id),
                                               slice,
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
