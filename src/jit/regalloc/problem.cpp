#include "jit/regalloc/problem.h"

#include "jit/transfer_storage.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <bitset>
#include <limits>
#include <span>

namespace cl::jit::regalloc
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
                const auto *fixed = o.requirement.fixed_location_if();
                return !fixed || target.valid_fixed(range.type, *fixed);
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
                const auto *fixed = def.requirement.fixed_location_if();
                const bool fixed_register = fixed && fixed->is_register();
                if(def.anchor.kind() == Temporary)
                    return def.position == early(def.position) &&
                           (fixed_register ||
                            def.requirement.kind() ==
                                LocationRequirement::Kind::AnyRegister);
                return def.anchor.kind() == Clobber &&
                       def.position == late(def.position) && fixed != nullptr;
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

        bool valid_connections(const LiveRangeScan &scan)
        {
            absl::flat_hash_map<BlockEdgeId, std::pair<Position, Position>>
                arms;
            absl::flat_hash_set<OccurrenceAnchor> arguments;
            absl::flat_hash_set<std::pair<BlockEdgeId, InstructionId>>
                parameters;
            absl::flat_hash_set<InstructionId> reused;
            for(const Connection &connection: scan.connections)
            {
                const auto &source = connection.source;
                const auto &destination = connection.destination;
                if(!scan.contains(source) || !scan.contains(destination) ||
                   scan.range(source.range).type !=
                       scan.range(destination.range).type)
                    return false;
                const Occurrence &from = scan.occurrence(source);
                const Occurrence &to = scan.occurrence(destination);
                using enum OccurrenceAnchor::Kind;
                if(to.anchor.kind() != Result ||
                   from.position != early(from.position) ||
                   to.position != late(to.position))
                    return false;
                const InstructionId result = to.anchor.instruction_id();
                if(from.anchor.kind() == EdgeArgument)
                {
                    const BlockEdgeId edge = from.anchor.edge_id();
                    const std::pair positions{from.position, to.position};
                    if(arms.try_emplace(edge, positions).first->second !=
                           positions ||
                       !arguments.insert(from.anchor).second ||
                       !parameters.emplace(edge, result).second)
                        return false;
                }
                else if(from.anchor.kind() != Operand ||
                        from.anchor.instruction_id() != result ||
                        to.position != late(from.position) ||
                        !reused.insert(result).second)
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

            bool add(Interval interval, const PhysicalLocation *fixed)
            {
                const bool first = interval.start == early(interval.start);
                const bool second = interval.stop == next(interval.start);
                if(fixed)
                {
                    const size_t n = fixed->reg().number();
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

    bool LiveRangeScan::fits_index_limits() const
    {
        // Each active slice consumes an occurrence or two covered positions.
        // Each split appends two children and retains the retired parent.
        uint64_t remaining = uint64_t{1} << 32;
        for(const LiveRange &range: live_ranges)
        {
            const Interval interval = range.interval();
            const Position length = interval.stop - interval.start;
            if(length > remaining ||
               range.occurrences.size() > (remaining - length) / 2)
                return false;
            remaining -= length + 2 * range.occurrences.size();
        }
        return true;
    }

    bool well_formed(const AllocationTarget &target, const LiveRangeScan &scan)
    {
        absl::flat_hash_set<OccurrenceAnchor> anchors;
        std::vector<StackExtent> cells;
        for(const LiveRange &range: scan.live_ranges)
        {
            if(!valid_range(target, range))
                return false;
            for(const Occurrence &o: range.occurrences)
            {
                if(!anchors.insert(o.anchor).second)
                    return false;
                const auto *fixed = o.requirement.fixed_location_if();
                if(fixed && fixed->is_stack())
                    cells.push_back(
                        std::get<StackExtent>(storage(range.type, *fixed)));
            }
        }

        // Distinct cells must be disjoint even if their lifetimes are disjoint.
        std::ranges::sort(cells, {}, [](const StackExtent &cell) {
            return std::pair{cell.location.kind(), cell.location.byte_offset()};
        });
        for(size_t i = 1; i < cells.size(); ++i)
            if(cells[i - 1] != cells[i] && interferes(cells[i - 1], cells[i]))
                return false;
        return valid_connections(scan);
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
        absl::flat_hash_set<std::pair<Position, StackLocation>> fixed_cells;
        for(const LiveRange &range: scan.live_ranges)
        {
            const RegisterClass cls = register_class(range.type);
            for(const Occurrence &o: range.occurrences)
            {
                if(o.requirement.kind() ==
                   LocationRequirement::Kind::AnyLocation)
                    continue;
                const Interval interval = o.minimum_coverage();
                const auto *fixed = o.requirement.fixed_location_if();
                if(fixed && fixed->is_stack())
                {
                    // Well-formedness rules out partial aliases.
                    for(Position p = interval.start; p < interval.stop; ++p)
                        if(!fixed_cells.emplace(p, fixed->stack()).second)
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
}  // namespace cl::jit::regalloc
