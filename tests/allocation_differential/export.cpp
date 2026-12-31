#include "format.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace cl::jit::regalloc::differential
{
    using Json = nlohmann::json;

    Json encode_anchor(OccurrenceAnchor a)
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
        throw std::logic_error("unknown occurrence anchor");
    }

    std::string encode_location(const std::vector<StackExtent> &cells,
                                AllocationType type, PhysicalLocation location)
    {
        const std::string prefix(1, type_name(type).prefix);
        const Storage cell = storage(type, location);
        if(const auto *reg = std::get_if<PhysicalRegister>(&cell))
            return prefix + std::to_string(reg->number());

        // Multiple fixture indices can denote the same physical extent.
        const auto it = std::ranges::find(cells, std::get<StackExtent>(cell));
        if(it == cells.end())
            throw std::logic_error("unknown fixed stack extent");
        return prefix + "stack" + std::to_string(it - cells.begin());
    }

    namespace
    {
        Json encode_pool(const RegisterClassDefinition &pool)
        {
            Json order = Json::array();
            for(PhysicalRegister reg: pool.allocation_order())
                order.push_back(reg.number());
            return {{"allocatable", std::move(order)},
                    {"saved", pool.scratch().saved.number()},
                    {"temporary", pool.scratch().temporary.number()}};
        }

        std::string encode_requirement(std::vector<StackExtent> &cells,
                                       AllocationType type,
                                       LocationRequirement req)
        {
            using enum LocationRequirement::Kind;
            switch(req.kind())
            {
                case AnyLocation:
                    return req.register_preference() ==
                                   RegisterPreference::PreferRegister
                               ? "any_location_prefer_register"
                               : "any_location";
                case AnyRegister:
                    return "any_register";
                case FixedLocation:
                    {
                        const PhysicalLocation location = req.fixed_location();
                        if(location.is_stack())
                        {
                            const auto cell =
                                std::get<StackExtent>(storage(type, location));
                            if(std::ranges::find(cells, cell) == cells.end())
                                cells.push_back(cell);
                        }
                        return encode_location(cells, type, location);
                    }
            }
            throw std::logic_error("unknown location requirement");
        }
    }  // namespace

    std::string serialize_problem(const AllocationTarget &target,
                                  const ScanResult &result)
    {
        Json frequencies = Json::array();
        for(const Frequency f: result.frequencies)
            frequencies.push_back({f.start, f.frequency});

        const LiveRangeScan &scan = result.scan;
        std::vector<StackExtent> cells;
        Json ranges = Json::array();
        for(const LiveRange &range: scan.live_ranges)
        {
            Json occurrences = Json::array();
            for(const Occurrence &o: range.occurrences)
                occurrences.push_back(
                    {{"position", o.position},
                     {"kind", o.kind == OccurrenceKind::Def ? "def" : "use"},
                     {"anchor", encode_anchor(o.anchor)},
                     {"requirement",
                      encode_requirement(cells, range.type, o.requirement)}});
            ranges.push_back({{"type", type_name(range.type).name},
                              {"occurrences", std::move(occurrences)}});
        }
        Json fixed = Json::array();
        for(const StackExtent &cell: cells)
        {
            const auto area =
                std::ranges::find_if(fixed_areas, [&](const auto &entry) {
                    return entry.first == cell.location.kind();
                });
            if(area == std::end(fixed_areas))
                throw FormatError("invalid fixed stack area");
            fixed.push_back({{"kind", area->second},
                             {"byte_offset", cell.location.byte_offset()},
                             {"size", cell.byte_width}});
        }

        Json connections = Json::array();
        for(const Connection &c: scan.connections)
        {
            const auto source = scan.occurrence(c.source).anchor;
            connections.push_back(
                {source.kind() == OccurrenceAnchor::Kind::EdgeArgument
                     ? "block_edge"
                     : "same_as_input",
                 encode_anchor(source),
                 encode_anchor(scan.occurrence(c.destination).anchor)});
        }
        const Json problem = {
            {"version", 1},
            {"target",
             {{"gpr", encode_pool(target.register_class(RegisterClass::GPR))},
              {"simd", encode_pool(target.register_class(RegisterClass::SIMD))},
              {"fixed_cells", std::move(fixed)}}},
            {"frequencies", std::move(frequencies)},
            {"live_ranges", std::move(ranges)},
            {"connections", std::move(connections)}};
        return problem.dump();
    }
}  // namespace cl::jit::regalloc::differential
