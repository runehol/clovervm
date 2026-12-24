#ifndef CL_JIT_ALLOCATION_PROBLEM_TYPES_H
#define CL_JIT_ALLOCATION_PROBLEM_TYPES_H

#include "jit/allocation_target.h"
#include "jit/block_edge_id.h"
#include "jit/instruction_id.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <variant>
#include <vector>

namespace cl::jit::allocation
{
    using Position = uint64_t;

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
    struct AnyLocation
    {
    };
    struct AnyRegister
    {
    };
    struct FixedLocation
    {
        PhysicalLocation location;
    };
    using LocationRequirement =
        std::variant<AnyLocation, AnyRegister, FixedLocation>;

    struct Occurrence
    {
        Position position;
        OccurrenceKind kind;
        OccurrenceAnchor anchor;
        LocationRequirement requirement;
        bool benefits_from_register;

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

    struct BlockEdge
    {
        BlockEdgeId edge;
        size_t argument_index;
        InstructionId parameter;
    };
    struct SameAsInput
    {
        InstructionId instruction;
        size_t operand_index;
    };
    using Connection = std::variant<BlockEdge, SameAsInput>;

    inline OccurrenceAnchor source(const Connection &connection)
    {
        if(const auto *e = std::get_if<BlockEdge>(&connection))
            return OccurrenceAnchor::edge_argument(e->edge, e->argument_index);
        const auto &reuse = std::get<SameAsInput>(connection);
        return OccurrenceAnchor::operand(reuse.instruction,
                                         reuse.operand_index);
    }

    inline OccurrenceAnchor destination(const Connection &connection)
    {
        if(const auto *e = std::get_if<BlockEdge>(&connection))
            return OccurrenceAnchor::result(e->parameter);
        return OccurrenceAnchor::result(
            std::get<SameAsInput>(connection).instruction);
    }

    struct LiveRangeScan
    {
        std::vector<LiveRange> live_ranges;
        std::vector<Connection> connections;
    };

    bool well_formed(const AllocationTarget &target, const LiveRangeScan &scan);
    // Requires a well-formed scan.
    bool feasible(const AllocationTarget &target, const LiveRangeScan &scan);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PROBLEM_TYPES_H
