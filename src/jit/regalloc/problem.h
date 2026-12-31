#ifndef CL_JIT_REGALLOC_PROBLEM_TYPES_H
#define CL_JIT_REGALLOC_PROBLEM_TYPES_H

#include "jit/allocation_target.h"
#include "jit/block_edge_id.h"
#include "jit/instruction_id.h"
#include "jit/register_preference.h"
#include "util/dense_id.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace cl::jit::regalloc
{
    using Position = uint64_t;
    using OccurrenceIndex = uint32_t;
    using IntervalIndex = uint32_t;
    using RegisterBenefit = uint64_t;

    constexpr Position early(Position p) { return p & ~Position{1}; }
    constexpr Position late(Position p) { return early(p) + 1; }
    constexpr Position next(Position p) { return early(p) + 2; }

    struct Interval
    {
        Position start;
        Position stop;

        friend bool operator==(Interval, Interval) = default;
    };

    class OccurrenceAnchor
    {
    public:
        enum class Kind : uint8_t
        {
            Operand,
            Result,
            Temporary,
            Clobber,
            EdgeArgument
        };

        static OccurrenceAnchor operand(InstructionId id, size_t index)
        {
            return {Kind::Operand, id.value(), index};
        }
        static OccurrenceAnchor result(InstructionId id)
        {
            return {Kind::Result, id.value(), 0};
        }
        static OccurrenceAnchor temporary(InstructionId id, size_t index)
        {
            return {Kind::Temporary, id.value(), index};
        }
        static OccurrenceAnchor clobber(InstructionId id, size_t index)
        {
            return {Kind::Clobber, id.value(), index};
        }
        static OccurrenceAnchor edge_argument(BlockEdgeId edge, size_t index)
        {
            return {Kind::EdgeArgument, edge.value(), index};
        }

        Kind kind() const { return kind_; }
        size_t index() const { return index_; }
        InstructionId instruction_id() const
        {
            if(kind_ == Kind::EdgeArgument)
                fatal("edge argument has no instruction ID");
            return InstructionId(owner_);
        }
        BlockEdgeId edge_id() const
        {
            if(kind_ != Kind::EdgeArgument)
                fatal("instruction occurrence has no edge ID");
            return BlockEdgeId(owner_);
        }

        friend bool operator==(OccurrenceAnchor, OccurrenceAnchor) = default;

        template <typename H> friend H AbslHashValue(H hash, OccurrenceAnchor a)
        {
            return H::combine(std::move(hash), a.kind_, a.owner_, a.index_);
        }

    private:
        OccurrenceAnchor(Kind kind, uint32_t owner, size_t index)
            : kind_(kind), owner_(owner), index_(index)
        {
        }
        Kind kind_;
        uint32_t owner_;
        size_t index_;
    };

    enum class OccurrenceKind : uint8_t
    {
        Use,
        Def
    };

    class LocationRequirement
    {
    public:
        enum class Kind : uint8_t
        {
            AnyLocation,
            AnyRegister,
            FixedLocation
        };
        static LocationRequirement
        any_location(RegisterPreference preference = RegisterPreference::None)
        {
            return LocationRequirement(preference);
        }
        static LocationRequirement any_register()
        {
            return LocationRequirement();
        }
        static LocationRequirement fixed(PhysicalLocation location)
        {
            return LocationRequirement(location);
        }

        Kind kind() const { return kind_; }
        RegisterPreference register_preference() const
        {
            assert(kind_ == Kind::AnyLocation);
            return preference_;
        }
        PhysicalLocation fixed_location() const
        {
            assert(kind_ == Kind::FixedLocation);
            return location_;
        }
        const PhysicalLocation *fixed_location_if() const
        {
            return kind_ == Kind::FixedLocation ? &location_ : nullptr;
        }
        bool benefits_from_register() const
        {
            switch(kind_)
            {
                case Kind::AnyLocation:
                    return preference_ == RegisterPreference::PreferRegister;
                case Kind::AnyRegister:
                    return true;
                case Kind::FixedLocation:
                    return location_.is_register();
            }
            __builtin_unreachable();
        }

    private:
        LocationRequirement() : kind_(Kind::AnyRegister) {}
        explicit LocationRequirement(RegisterPreference preference)
            : kind_(Kind::AnyLocation), preference_(preference)
        {
        }
        explicit LocationRequirement(PhysicalLocation location)
            : kind_(Kind::FixedLocation), location_(location)
        {
        }
        Kind kind_;
        union
        {
            RegisterPreference preference_;
            PhysicalLocation location_;
        };
    };

    struct Occurrence
    {
        Position position;
        OccurrenceKind kind;
        OccurrenceAnchor anchor;
        LocationRequirement requirement;

        // Earliest transfer boundary at which a cut may follow this occurrence.
        Position order_position() const
        {
            return kind == OccurrenceKind::Use ? early(position)
                                               : next(position);
        }

        Interval minimum_coverage() const
        {
            if(kind == OccurrenceKind::Use)
                return {early(position), position + 1};
            return {position, next(position)};
        }
    };

    struct LiveRange
    {
        AllocationType type;
        std::vector<Occurrence> occurrences;

        Interval interval() const
        {
            return {occurrences.front().position,
                    occurrences.back().minimum_coverage().stop};
        }
    };

    using LiveRangeId = DenseId<LiveRange>;

    struct LiveRangeOccurrence
    {
        LiveRangeId range;
        OccurrenceIndex index;

        friend bool operator==(LiveRangeOccurrence,
                               LiveRangeOccurrence) = default;
    };

    // The source anchor distinguishes edge arguments from reused operands.
    struct Connection
    {
        LiveRangeOccurrence source;
        LiveRangeOccurrence destination;
        // Estimated executions per invocation. Straight-line code defaults to
        // one.
        uint64_t frequency = 1;
    };

    struct LiveRangeScan
    {
        std::vector<LiveRange> live_ranges;
        std::vector<Connection> connections;

        // Requires well-formed ranges. Check before packing or using occurrence
        // indices.
        bool fits_index_limits() const;

        const LiveRange &range(LiveRangeId id) const
        {
            return live_ranges[id.value()];
        }

        bool contains(LiveRangeOccurrence ref) const
        {
            return ref.range.value() < live_ranges.size() &&
                   ref.index < range(ref.range).occurrences.size();
        }

        const Occurrence &occurrence(LiveRangeOccurrence ref) const
        {
            return range(ref.range).occurrences[ref.index];
        }
    };

    bool well_formed(const AllocationTarget &target, const LiveRangeScan &scan);
    // Requires a well-formed scan.
    bool feasible(const AllocationTarget &target, const LiveRangeScan &scan);
}  // namespace cl::jit::regalloc

#endif  // CL_JIT_REGALLOC_PROBLEM_TYPES_H
