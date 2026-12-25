#include "jit/allocation/live_range_scanner.h"

#include "runtime/fatal.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cl::jit::allocation
{
    LiveRangeScanner::LiveRangeScanner(const ControlFlowGraph &graph,
                                       const AllocationConstraints &constraints)
        : graph_(graph)
    {
        assert(graph.is_published() && graph.ir_level() == IRLevel::MachineSSA);
        for(const InstructionAllocationConstraints &override:
            constraints.instruction_overrides())
        {
            override.validate(*graph.storage());
            if(!overrides_.emplace(override.instruction_id(), &override).second)
                fatal("duplicate JIT allocation constraint override");
        }
    }

    const InstructionAllocationConstraints *
    LiveRangeScanner::take_override(InstructionId id)
    {
        const auto it = overrides_.find(id);
        if(it == overrides_.end())
            return nullptr;
        const InstructionAllocationConstraints *override = it->second;
        overrides_.erase(it);
        return override;
    }

    void LiveRangeScanner::require_all_overrides_consumed() const
    {
        if(!overrides_.empty())
            fatal("JIT allocation constraint override names an instruction "
                  "outside the graph");
    }

    LiveRangeOccurrence
    LiveRangeScanner::define(Instruction instruction, Position position,
                             LocationRequirement requirement)
    {
        auto &ranges = result.scan.live_ranges;
        if(!std::in_range<uint32_t>(ranges.size()))
            fatal("too many JIT live ranges");
        const LiveRangeId id(static_cast<uint32_t>(ranges.size()));
        if(!value_ranges_.emplace(instruction.id(), id).second)
            fatal("duplicate JIT allocator ProgramValue definition");
        ranges.push_back({allocation_type_for_representation(
                              instruction.value_representation()),
                          {}});
        ranges.back().occurrences.push_back(
            {position, OccurrenceKind::Def,
             OccurrenceAnchor::result(instruction.id()), requirement, false});
        return {id, 0};
    }

    LiveRangeOccurrence LiveRangeScanner::use(InstructionId definition,
                                              Position position,
                                              OccurrenceAnchor anchor,
                                              LocationRequirement requirement)
    {
        const auto it = value_ranges_.find(definition);
        if(it == value_ranges_.end())
            fatal("JIT allocator use has no definition in this block");
        const LiveRangeId id = it->second;
        auto &occurrences = result.scan.live_ranges[id.value()].occurrences;
        if(!std::in_range<OccurrenceIndex>(occurrences.size()))
            fatal("too many JIT live range occurrences");
        const auto index = static_cast<OccurrenceIndex>(occurrences.size());
        occurrences.push_back(
            {position, OccurrenceKind::Use, anchor, requirement, false});
        return {id, index};
    }

    void LiveRangeScanner::begin_block(const Block &block,
                                       BlockPositions positions)
    {
        value_ranges_.clear();
        append_frequency(result.frequencies, positions.start,
                         block_frequency(block.loop_depth()));
        for(Instruction parameter: block.parameters())
        {
            const auto *override = take_override(parameter.id());
            if(override && (!override->temporaries().empty() ||
                            override->clobbers().size() != 0))
                fatal(
                    "JIT block parameters cannot have temporaries or clobbers");

            LocationRequirement requirement = AnyLocation{};
            if(&block == graph_.normal_entry_block())
                requirement = AnyRegister{};
            if(override && override->result_override())
            {
                const auto &req = override->result_override()->requirement;
                using Kind = cl::jit::LocationRequirement::Kind;
                if(req.kind() == Kind::FixedLocation)
                    requirement = FixedLocation{req.fixed_location()};
                else if(req.kind() == Kind::AnyRegister)
                    requirement = AnyRegister{};
                else
                    fatal("invalid JIT block parameter requirement");
            }
            const auto endpoint =
                define(parameter, positions.parameters(), requirement);
            if(!parameters.emplace(parameter.id(), endpoint).second)
                fatal("duplicate JIT block parameter");
        }
    }

    void LiveRangeScanner::scan_edge_arguments(const Block &block,
                                               Position exit)
    {
        for(const BlockEdge *edge: block.block_successor_edges())
        {
            const auto &args = edge->arguments();
            const auto &targets = edge->target()->parameter_ids();
            assert(args.size() == targets.size());
            for(size_t i = 0; i < args.size(); ++i)
            {
                const auto source =
                    use(args[i].instruction_id(), exit,
                        OccurrenceAnchor::edge_argument(edge->id(), i),
                        AnyLocation{});
                // A forward target may not have a range yet.
                arguments.push_back({source, targets[i]});
            }
        }
    }
}  // namespace cl::jit::allocation
