#include "jit/allocation/problem.h"

#include "jit/transfer_storage.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <bitset>
#include <limits>

namespace cl::jit::allocation
{
    namespace
    {
        bool valid_range(const AllocationTarget &target, const LiveRange &range)
        {
            if(range.occurrences.empty())
                return false;
            const Occurrence &def = range.occurrences.front();
            Position previous = def.position;
            for(const Occurrence &o: range.occurrences)
            {
                // Leave room for the exclusive end of the instruction.
                if(o.position >= std::numeric_limits<Position>::max() - 1 ||
                   o.position < previous)
                    return false;
                previous = o.position;
                const auto *fixed = std::get_if<FixedLocation>(&o.requirement);
                if(fixed && !target.valid_fixed(range.type, fixed->location))
                    return false;
                using enum OccurrenceAnchor::Kind;
                if(&o == &def)
                {
                    if(o.kind != OccurrenceKind::Def)
                        return false;
                    if(o.anchor.kind() == Result)
                        continue;
                    if(range.occurrences.size() != 1)
                        return false;
                    const bool fixed_register =
                        fixed && fixed->location.is_register();
                    if(o.anchor.kind() == Temporary)
                        return o.position == early(o.position) &&
                               (fixed_register ||
                                std::holds_alternative<AnyRegister>(
                                    o.requirement));
                    return o.anchor.kind() == Clobber &&
                           o.position == late(o.position) && fixed_register;
                }
                if(o.kind != OccurrenceKind::Use ||
                   early(o.position) < next(def.position))
                    return false;
                if(o.anchor.kind() != Operand &&
                   !(o.anchor.kind() == EdgeArgument &&
                     o.position == early(o.position)))
                    return false;
            }
            return true;
        }

        struct Endpoint
        {
            Position position;
            AllocationType type;
        };

        using Endpoints = absl::flat_hash_map<OccurrenceAnchor, Endpoint>;

        bool valid_connections(const Endpoints &endpoints,
                               const std::vector<Connection> &connections)
        {
            absl::flat_hash_map<BlockEdgeId, std::pair<Position, Position>>
                arms;
            absl::flat_hash_set<OccurrenceAnchor> arguments;
            absl::flat_hash_set<std::pair<BlockEdgeId, InstructionId>>
                parameters;
            absl::flat_hash_set<InstructionId> reused;
            for(const Connection &connection: connections)
            {
                const auto from = endpoints.find(source(connection));
                const auto to = endpoints.find(destination(connection));
                if(from == endpoints.end() || to == endpoints.end() ||
                   from->second.type != to->second.type)
                    return false;
                const Position p = from->second.position;
                const Position q = to->second.position;
                if(p != early(p) || q != late(q))
                    return false;
                if(const auto *e = std::get_if<BlockEdge>(&connection))
                {
                    const std::pair positions{p, q};
                    if(arms.try_emplace(e->edge, positions).first->second !=
                           positions ||
                       !arguments.insert(from->first).second ||
                       !parameters.emplace(e->edge, e->parameter).second)
                        return false;
                }
                else if(q != late(p) ||
                        !reused.insert(to->first.instruction_id()).second)
                    return false;
            }
            return true;
        }

        using Mask = std::bitset<PhysicalRegister::MaxRegistersPerClass>;

        // One register class at one instruction. A full demand must keep
        // the same register through both phases.
        struct Pressure
        {
            Mask fixed_early;
            Mask fixed_late;
            size_t early_only = 0;
            size_t late_only = 0;
            size_t full = 0;

            bool add(Interval interval, const FixedLocation *fixed)
            {
                const bool first = interval.start == early(interval.start);
                const bool second = interval.stop == next(interval.start);
                if(fixed)
                {
                    const size_t n = fixed->location.reg().number();
                    if((first && fixed_early[n]) || (second && fixed_late[n]))
                        return false;
                    if(first)
                        fixed_early.set(n);
                    if(second)
                        fixed_late.set(n);
                }
                else if(first && second)
                    ++full;
                else if(first)
                    ++early_only;
                else
                    ++late_only;
                return true;
            }

            bool fits(Mask pool) const
            {
                return early_only + full <= (pool & ~fixed_early).count() &&
                       late_only + full <= (pool & ~fixed_late).count() &&
                       full <= (pool & ~fixed_early & ~fixed_late).count();
            }
        };
    }  // namespace

    bool well_formed(const AllocationTarget &target, const LiveRangeScan &scan)
    {
        Endpoints endpoints;
        std::vector<StackExtent> cells;
        for(const LiveRange &range: scan.live_ranges)
        {
            if(!valid_range(target, range))
                return false;
            for(const Occurrence &o: range.occurrences)
            {
                if(!endpoints
                        .emplace(o.anchor, Endpoint{o.position, range.type})
                        .second)
                    return false;
                const auto *fixed = std::get_if<FixedLocation>(&o.requirement);
                if(fixed && fixed->location.is_stack())
                    cells.push_back(std::get<StackExtent>(
                        storage(range.type, fixed->location)));
            }
        }

        // Distinct cells must be disjoint even if their lifetimes are disjoint.
        std::ranges::sort(cells, {}, &StackExtent::byte_offset);
        for(size_t i = 1; i < cells.size(); ++i)
            if(cells[i - 1] != cells[i] && interferes(cells[i - 1], cells[i]))
                return false;
        return valid_connections(endpoints, scan.connections);
    }

    bool feasible(const AllocationTarget &target, const LiveRangeScan &scan)
    {
        Mask pools[static_cast<size_t>(RegisterClass::Count)];
        for(RegisterClass cls: {RegisterClass::GPR, RegisterClass::SIMD})
            for(PhysicalRegister reg:
                target.register_class(cls).allocation_order())
                pools[static_cast<size_t>(cls)].set(reg.number());

        absl::flat_hash_map<std::pair<Position, RegisterClass>, Pressure>
            pressure;
        absl::flat_hash_set<std::pair<Position, int32_t>> fixed_cells;
        for(const LiveRange &range: scan.live_ranges)
        {
            const RegisterClass cls = register_class(range.type);
            for(const Occurrence &o: range.occurrences)
            {
                if(std::holds_alternative<AnyLocation>(o.requirement))
                    continue;
                const Interval interval = o.minimum_coverage();
                const auto *fixed = std::get_if<FixedLocation>(&o.requirement);
                if(fixed && fixed->location.is_stack())
                {
                    // Well-formedness rules out partial aliases.
                    for(Position p = interval.start; p < interval.stop; ++p)
                        if(!fixed_cells
                                .emplace(p,
                                         fixed->location.stack().byte_offset())
                                .second)
                            return false;
                }
                else if(!pressure[{early(o.position), cls}].add(interval,
                                                                fixed))
                    return false;
            }
        }
        for(const auto &[key, demand]: pressure)
            if(!demand.fits(pools[static_cast<size_t>(key.second)]))
                return false;
        return true;
    }
}  // namespace cl::jit::allocation
