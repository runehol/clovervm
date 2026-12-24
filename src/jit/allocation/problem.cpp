#include "jit/allocation/problem.h"

#include "jit/transfer_storage.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <bitset>
#include <limits>
#include <span>

namespace cl::jit::allocation
{
    namespace
    {
        bool valid_range(const AllocationTarget &target, const LiveRange &range)
        {
            if(range.occurrences.empty())
                return false;
            const auto valid_occurrence = [&](const Occurrence &o) {
                // Leave room for the exclusive end of the instruction.
                if(o.position >= std::numeric_limits<Position>::max() - 1)
                    return false;
                const auto *fixed = std::get_if<FixedLocation>(&o.requirement);
                return !fixed ||
                       target.valid_fixed(range.type, fixed->location);
            };

            using enum OccurrenceAnchor::Kind;
            const Occurrence &def = range.occurrences.front();
            const auto uses = std::span(range.occurrences).subspan(1);
            if(def.kind != OccurrenceKind::Def || !valid_occurrence(def))
                return false;
            if(def.anchor.kind() != Result)
            {
                if(!uses.empty())
                    return false;
                const auto *fixed =
                    std::get_if<FixedLocation>(&def.requirement);
                const bool fixed_register =
                    fixed && fixed->location.is_register();
                if(def.anchor.kind() == Temporary)
                    return def.position == early(def.position) &&
                           (fixed_register ||
                            std::holds_alternative<AnyRegister>(
                                def.requirement));
                return def.anchor.kind() == Clobber &&
                       def.position == late(def.position) && fixed_register;
            }

            Position earliest = next(def.position);
            for(const Occurrence &use: uses)
            {
                if(use.kind != OccurrenceKind::Use || use.position < earliest ||
                   !valid_occurrence(use))
                    return false;
                if(use.anchor.kind() != Operand &&
                   !(use.anchor.kind() == EdgeArgument &&
                     use.position == early(use.position)))
                    return false;
                earliest = use.position;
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
