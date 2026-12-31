#include "format.h"

#include <absl/container/flat_hash_map.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

namespace cl::jit::regalloc::differential
{
    namespace
    {
        using Json = nlohmann::json;

        void fields(const Json &j, std::initializer_list<const char *> names)
        {
            if(!j.is_object())
                throw FormatError("expected object");
            for(const char *name: names)
                if(!j.contains(name))
                    throw FormatError(std::string("missing field: ") + name);
            if(j.size() != names.size())
                throw FormatError("unexpected field");
        }

        const Json &array(const Json &j)
        {
            if(!j.is_array())
                throw FormatError("expected array");
            return j;
        }

        uint64_t natural(const Json &j)
        {
            if(!j.is_number_unsigned())
                throw FormatError("expected unsigned 64-bit integer");
            return j.get<uint64_t>();
        }

        PhysicalRegister reg(RegisterClass cls, uint64_t number)
        {
            if(number >= PhysicalRegister::MaxRegistersPerClass)
                throw FormatError("register out of range");
            return {cls, static_cast<uint8_t>(number)};
        }

        RegisterClassDefinition pool(const Json &j, RegisterClass cls)
        {
            fields(j, {"allocatable", "saved", "temporary"});
            const ScratchPair scratch{reg(cls, natural(j.at("saved"))),
                                      reg(cls, natural(j.at("temporary")))};
            if(scratch.saved == scratch.temporary)
                throw FormatError("scratch registers must be distinct");
            RegisterSet members;
            std::vector<PhysicalRegister> order;
            for(const Json &n: array(j.at("allocatable")))
            {
                const PhysicalRegister r = reg(cls, natural(n));
                if(members.contains(r) || r == scratch.saved ||
                   r == scratch.temporary)
                    throw FormatError("duplicate or reserved register in pool");
                members.insert(r);
                order.push_back(r);
            }
            return {cls, order, scratch};
        }

        StackExtent fixed_cell(const Json &j)
        {
            fields(j, {"kind", "byte_offset", "size"});
            const Json &offset = j.at("byte_offset");
            if(!offset.is_number_integer() ||
               (offset.is_number_unsigned()
                    ? !std::in_range<int32_t>(offset.get<uint64_t>())
                    : !std::in_range<int32_t>(offset.get<int64_t>())))
                throw FormatError("byte_offset outside int32");
            const uint64_t size = natural(j.at("size"));
            if(size != 4 && size != 8 && size != 16)
                throw FormatError("invalid fixed cell size");
            for(const auto &[area, name]: fixed_areas)
                if(j.at("kind") == name)
                    return {{area, offset.get<int32_t>()},
                            static_cast<uint8_t>(size)};
            throw FormatError("invalid fixed stack area");
        }

        std::vector<Frequency> frequencies(const Json &j)
        {
            std::vector<Frequency> result;
            Position previous = 0;
            for(const Json &entry: array(j))
            {
                if(array(entry).size() != 2)
                    throw FormatError("expected [start, frequency]");
                const Position start = natural(entry[0]);
                const uint64_t count = natural(entry[1]);
                if(start != early(start) ||
                   (result.empty() ? start != 0 : start <= previous))
                    throw FormatError(
                        "expected increasing Early positions starting at zero");
                previous = start;
                if(count == 0 || count > 1000000000)
                    throw FormatError("frequency outside 1..1000000000");
                if(result.empty() || result.back().frequency != count)
                    result.push_back({start, count});
            }
            if(result.empty())
                throw FormatError("missing initial frequency");
            return result;
        }

        OccurrenceAnchor anchor(const Json &j)
        {
            if(array(j).size() != 2 && j.size() != 3)
                throw FormatError("invalid anchor length");
            const uint64_t owner = natural(j[1]);
            if(owner > std::numeric_limits<uint32_t>::max())
                throw FormatError("instruction or edge ID outside uint32");
            const auto id = static_cast<uint32_t>(owner);
            if(j.size() == 2 && j[0] == "result")
                return OccurrenceAnchor::result(InstructionId(id));
            if(j.size() != 3)
                throw FormatError("expected indexed anchor");
            const size_t index = natural(j[2]);
            if(j[0] == "edge_argument")
                return OccurrenceAnchor::edge_argument(BlockEdgeId(id), index);
            if(j[0] == "operand")
                return OccurrenceAnchor::operand(InstructionId(id), index);
            if(j[0] == "temporary")
                return OccurrenceAnchor::temporary(InstructionId(id), index);
            if(j[0] == "clobber")
                return OccurrenceAnchor::clobber(InstructionId(id), index);
            throw FormatError("invalid occurrence anchor");
        }

        void decode_connections(const Json &j, Problem &problem)
        {
            LiveRangeScan &scan = problem.scan;
            const Json &connections = array(j);
            if(connections.empty())
                return;

            absl::flat_hash_map<OccurrenceAnchor, LiveRangeOccurrence> refs;
            for(size_t i = 0; i < scan.live_ranges.size(); ++i)
            {
                if(!std::in_range<uint32_t>(i))
                    throw FormatError("live range ID outside uint32");
                const LiveRangeId id(static_cast<uint32_t>(i));
                const auto &occurrences = scan.range(id).occurrences;
                for(OccurrenceIndex k = 0; k < occurrences.size(); ++k)
                    refs.emplace(occurrences[k].anchor,
                                 LiveRangeOccurrence{id, k});
            }

            scan.connections.reserve(connections.size());
            for(const Json &c: connections)
            {
                if(array(c).size() != 3)
                    throw FormatError("expected connection with two anchors");
                const OccurrenceAnchor src = anchor(c[1]);
                const OccurrenceAnchor dst = anchor(c[2]);
                using enum OccurrenceAnchor::Kind;
                if(!((c[0] == "block_edge" && src.kind() == EdgeArgument) ||
                     (c[0] == "same_as_input" && src.kind() == Operand)))
                    throw FormatError("connection kind disagrees with source");
                const auto from = refs.find(src);
                const auto to = refs.find(dst);
                if(from == refs.end() || to == refs.end())
                    throw FormatError("unknown connection endpoint");
                // SameAsInput endpoints are in the same instruction, so the
                // edge frequency formula also gives the instruction frequency.
                const auto frequency = [&](LiveRangeOccurrence ref) {
                    return frequency_at(problem.frequencies,
                                        scan.occurrence(ref).position);
                };
                scan.connections.push_back(
                    {from->second, to->second,
                     std::min(frequency(from->second), frequency(to->second))});
            }
        }

        constexpr TypeName types[] = {
            {AllocationType::GPR32Raw, "gpr32_raw", 'w'},
            {AllocationType::GPR64Raw, "gpr64_raw", 'x'},
            {AllocationType::GPR64Tagged, "gpr64_tagged", 't'},
            {AllocationType::SIMD64, "simd64", 'd'},
            {AllocationType::SIMD128, "simd128", 'q'}};

        TypeName allocation_type(const Json &name)
        {
            for(TypeName type: types)
                if(name == type.name)
                    return type;
            throw FormatError("unknown allocation type");
        }

        PlacementRequest physical(std::string_view name, TypeName type,
                                  const std::vector<StackExtent> &cells)
        {
            if(!name.starts_with(type.prefix))
                throw FormatError("wrong allocation type");
            name.remove_prefix(1);
            const bool stack = name.starts_with("stack");
            if(stack)
                name.remove_prefix(5);
            uint64_t index;
            const char *begin = name.data();
            const char *end = begin + name.size();
            const auto [ptr, ec] = std::from_chars(begin, end, index);
            if(ec != std::errc{} || ptr != end ||
               (name.size() > 1 && name.front() == '0'))
                throw FormatError("invalid location index");
            if(!stack)
                return reg(register_class(type.type), index);
            if(index >= cells.size())
                throw FormatError("unknown fixed cell");
            return cells[index];
        }

        LocationRequirement requirement(std::string_view name, TypeName type,
                                        const std::vector<StackExtent> &cells)
        {
            if(name == "any_location")
                return LocationRequirement::any_location();
            if(name == "any_location_prefer_register")
                return LocationRequirement::any_location(
                    RegisterPreference::PreferRegister);
            if(name == "any_register")
                return LocationRequirement::any_register();
            const auto location =
                fixed_location(type.type, physical(name, type, cells));
            if(!location)
                throw FormatError("wrong-sized fixed cell");
            return LocationRequirement::fixed(*location);
        }

        PlacementRequest placement(const Json &j, AllocationType type,
                                   const std::vector<StackExtent> &cells)
        {
            if(j.is_string())
                return physical(j.get_ref<const std::string &>(),
                                type_name(type), cells);
            fields(j, {"spill", "size"});
            return SpillRequest{natural(j.at("size")), natural(j.at("spill"))};
        }

        void decode_actions(Problem &problem, const Json &actions)
        {
            absl::flat_hash_map<OccurrenceAnchor, BundleId> by_anchor;
            const auto &bundles = problem.packed.bundles;
            for(size_t i = 0; i < bundles.size(); ++i)
                if(!by_anchor
                        .emplace(bundles[i].occurrences.at(0).anchor,
                                 BundleId(static_cast<uint32_t>(i)))
                        .second)
                    throw std::logic_error("duplicate bundle anchor");

            for(const Json &action: array(actions))
            {
                const bool place = action.contains("place");
                const char *key = place ? "place" : "split";
                fields(action, {key});
                const Json &body = action.at(key);
                const auto it = by_anchor.find(anchor(body.at("bundle")));
                if(it == by_anchor.end())
                    throw FormatError("unknown bundle");
                const BundleId id = it->second;
                const uint64_t slice = natural(body.at("slice"));
                if(place)
                {
                    fields(body, {"bundle", "slice", "location"});
                    const AllocationType type = problem.packed.bundle(id).type;
                    problem.actions.push_back(
                        {id, slice,
                         placement(body.at("location"), type,
                                   problem.fixed_cells)});
                }
                else
                {
                    fields(body, {"bundle", "slice", "index", "transfer"});
                    const Json &point = body.at("transfer");
                    std::optional<Position> transfer;
                    if(!point.is_null())
                        transfer = natural(point);
                    problem.actions.push_back(
                        {id, slice,
                         SplitAction{natural(body.at("index")), transfer}});
                }
            }
        }

        LiveRange live_range(const Json &j,
                             const std::vector<StackExtent> &cells)
        {
            fields(j, {"type", "occurrences"});
            const TypeName type = allocation_type(j.at("type"));
            LiveRange range{type.type, {}};
            const Json &occurrences = array(j.at("occurrences"));
            if(!std::in_range<OccurrenceIndex>(occurrences.size()))
                throw FormatError("live range occurrence count outside uint32");
            for(const Json &o: occurrences)
            {
                fields(o, {"position", "kind", "anchor", "requirement"});
                const Json &kind = o.at("kind");
                if(kind != "def" && kind != "use")
                    throw FormatError("invalid occurrence kind");
                range.occurrences.push_back(
                    {natural(o.at("position")),
                     kind == "def" ? OccurrenceKind::Def : OccurrenceKind::Use,
                     anchor(o.at("anchor")),
                     requirement(
                         o.at("requirement").get_ref<const std::string &>(),
                         type, cells)});
            }
            return range;
        }
    }  // namespace

    TypeName type_name(AllocationType type)
    {
        for(TypeName entry: types)
            if(entry.type == type)
                return entry;
        throw std::logic_error("unknown packed allocation type");
    }

    Problem parse_problem(std::string_view text)
    {
        try
        {
            Json input = Json::parse(text);
            Json actions = Json::array();
            if(input.contains("actions"))
            {
                actions = std::move(input.at("actions"));
                input.erase("actions");
            }
            fields(input, {"version", "target", "frequencies", "live_ranges",
                           "connections"});
            if(natural(input.at("version")) != 1)
                throw FormatError("unsupported version");
            const Json &target = input.at("target");
            fields(target, {"gpr", "simd", "fixed_cells"});
            Problem problem{{pool(target.at("gpr"), RegisterClass::GPR),
                             pool(target.at("simd"), RegisterClass::SIMD)},
                            {},
                            frequencies(input.at("frequencies")),
                            {},
                            {},
                            {}};
            for(const Json &cell: array(target.at("fixed_cells")))
                problem.fixed_cells.push_back(fixed_cell(cell));
            // The allocator owns the entire negative spill range.
            const int64_t available =
                -int64_t{std::numeric_limits<int32_t>::min()};
            if(array(actions).size() > static_cast<uint64_t>(available) / 32)
                throw FormatError(
                    "insufficient spill space for fixture actions");
            for(const Json &range: array(input.at("live_ranges")))
                problem.scan.live_ranges.push_back(
                    live_range(range, problem.fixed_cells));
            decode_connections(input.at("connections"), problem);
            if(!well_formed(problem.target, problem.scan))
                throw FormatError("ill-formed allocation problem");
            if(!problem.scan.fits_index_limits())
                throw FormatError(
                    "register allocation exceeds 32-bit index capacity");
            problem.packed = finalize(problem.target, problem.scan,
                                      pack(problem.scan), problem.frequencies);
            decode_actions(problem, actions);
            return problem;
        }
        catch(const Json::exception &e)
        {
            throw FormatError(e.what());
        }
    }
}  // namespace cl::jit::regalloc::differential
