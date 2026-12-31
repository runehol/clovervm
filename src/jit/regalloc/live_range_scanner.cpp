#include "jit/regalloc/live_range_scanner.h"

#include "jit/allocation_constraints.h"
#include "jit/compilation_storage.h"
#include "jit/regalloc/numbering.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/inlined_vector.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace cl::jit::regalloc
{
    namespace
    {
        class LiveRangeScanner
        {
        public:
            // The graph and its constraint overrides must outlive the scanner.
            LiveRangeScanner(const ControlFlowGraph &graph,
                             const AllocationConstraints &constraints);
            Result<ScanResult, RegisterAllocationError> scan();

        private:
            using Status = Result<void, RegisterAllocationError>;
            struct EdgeArgument
            {
                LiveRangeOccurrence source;
                InstructionId parameter;
                uint64_t frequency;
            };

            void connect_edges();
            void begin_block(const Block &block, BlockPositions positions);
            void scan_edge_arguments(const Block &block, Position exit);
            void require_all_overrides_consumed() const;

            Status scan_instruction(Instruction instruction, Position position);
            void scan_reservations(
                const InstructionAllocationConstraints &constraints,
                Position position);
            LiveRangeOccurrence add_range(AllocationType type,
                                          Position position,
                                          OccurrenceAnchor anchor,
                                          LocationRequirement requirement);
            void map_program_value(InstructionId definition, LiveRangeId range);
            const InstructionAllocationConstraints *
            take_override(InstructionId id);
            LiveRangeOccurrence define(Instruction instruction,
                                       Position position,
                                       LocationRequirement requirement);
            LiveRangeOccurrence use(InstructionId definition, Position position,
                                    OccurrenceAnchor anchor,
                                    LocationRequirement requirement);

            ScanResult result_;
            absl::flat_hash_map<InstructionId, LiveRangeOccurrence> parameters_;
            std::vector<EdgeArgument> arguments_;

            const ControlFlowGraph &graph_;
            absl::flat_hash_map<InstructionId,
                                const InstructionAllocationConstraints *>
                overrides_;
            absl::flat_hash_map<InstructionId, LiveRangeId> value_ranges_;
        };
    }  // namespace

    Result<ScanResult, RegisterAllocationError>
    scan_live_ranges(const ControlFlowGraph &graph,
                     const AllocationConstraints &constraints)
    {
        auto result = LiveRangeScanner(graph, constraints).scan();
        assert(!result ||
               well_formed(constraints.target(), result.value().scan));
        return result;
    }

    LiveRangeScanner::LiveRangeScanner(const ControlFlowGraph &graph,
                                       const AllocationConstraints &constraints)
        : graph_(graph)
    {
        assert(graph.is_published() && graph.ir_level() == IRLevel::MachineSSA);
        for(const InstructionAllocationConstraints &override:
            constraints.instruction_overrides())
        {
            override.validate(*graph.storage());
            for(const Clobber &clobber: override.clobbers())
                if(!constraints.target().valid_fixed(clobber.type,
                                                     clobber.location))
                    fatal("invalid JIT clobber location");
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

    Result<ScanResult, RegisterAllocationError> LiveRangeScanner::scan()
    {
        CL_TRY(for_each_numbered_block(
            graph_,
            [&](const Block &block, BlockPositions positions) -> Status {
                begin_block(block, positions);
                for(size_t i = 0; i < block.instruction_ids().size(); ++i)
                    CL_TRY(scan_instruction(block.instruction_at(i),
                                            positions.instruction(i)));
                scan_edge_arguments(block, positions.exit);
                return Status::ok();
            }));
        require_all_overrides_consumed();
        if(!result_.scan.fits_index_limits())
            fatal("JIT register allocation exceeds 32-bit index capacity");
        connect_edges();
        return Result<ScanResult, RegisterAllocationError>::ok(
            std::move(result_));
    }

    void LiveRangeScanner::map_program_value(InstructionId definition,
                                             LiveRangeId range)
    {
        if(!value_ranges_.emplace(definition, range).second)
            fatal("duplicate JIT allocator ProgramValue definition");
    }

    LiveRangeOccurrence
    LiveRangeScanner::add_range(AllocationType type, Position position,
                                OccurrenceAnchor anchor,
                                LocationRequirement requirement)
    {
        auto &ranges = result_.scan.live_ranges;
        if(!std::in_range<uint32_t>(ranges.size()))
            fatal("too many JIT live ranges");
        const LiveRangeId id(static_cast<uint32_t>(ranges.size()));
        ranges.push_back({type, {}});
        ranges.back().occurrences.push_back(
            {position, OccurrenceKind::Def, anchor, requirement});
        return {id, 0};
    }

    LiveRangeOccurrence
    LiveRangeScanner::define(Instruction instruction, Position position,
                             LocationRequirement requirement)
    {
        const auto endpoint = add_range(
            allocation_type_for_representation(
                instruction.value_representation()),
            position, OccurrenceAnchor::result(instruction.id()), requirement);
        map_program_value(instruction.id(), endpoint.range);
        return endpoint;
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
        auto &occurrences = result_.scan.live_ranges[id.value()].occurrences;
        assert(std::in_range<OccurrenceIndex>(occurrences.size()));
        const auto index = static_cast<OccurrenceIndex>(occurrences.size());
        occurrences.push_back(
            {position, OccurrenceKind::Use, anchor, requirement});
        return {id, index};
    }

    namespace
    {
        using Kind = cl::jit::LocationRequirement::Kind;

        LocationRequirement
        requirement_for(const cl::jit::LocationRequirement &req)
        {
            switch(req.kind())
            {
                case Kind::AnyRegister:
                    return LocationRequirement::any_register();
                case Kind::AnyLocation:
                    return LocationRequirement::any_location(
                        req.register_preference());
                case Kind::FixedLocation:
                    return LocationRequirement::fixed(req.fixed_location());
                case Kind::SameAsInput:
                    fatal("unhandled JIT SameAsInput constraint");
            }
            __builtin_unreachable();
        }
    }  // namespace

    void LiveRangeScanner::scan_reservations(
        const InstructionAllocationConstraints &constraints, Position position)
    {
        const InstructionId id = constraints.instruction_id();
        const auto &temporaries = constraints.temporaries();
        for(size_t i = 0; i < temporaries.size(); ++i)
        {
            const auto &req = temporaries[i].requirement;
            const RegisterClass cls =
                req.kind() == Kind::AnyRegister
                    ? req.register_class()
                    : req.fixed_location().reg().register_class();
            add_range(allocation_type_64(cls), position,
                      OccurrenceAnchor::temporary(id, i), requirement_for(req));
        }

        const auto &clobbers = constraints.clobbers();
        for(size_t i = 0; i < clobbers.size(); ++i)
        {
            const Clobber &clobber = clobbers[i];
            add_range(clobber.type, late(position),
                      OccurrenceAnchor::clobber(id, i),
                      LocationRequirement::fixed(clobber.location));
        }
    }

    LiveRangeScanner::Status
    LiveRangeScanner::scan_instruction(Instruction instruction,
                                       Position position)
    {
        // A poll has no operand or result occurrences.
        if(instruction.may_enter_safepoint())
        {
            const ReferenceMapId id = instruction.reference_map_id();
            if(id.value() >= graph_.reference_map_count())
                fatal("invalid JIT reference map ID");
            result_.reference_map_sites.push_back({position, id});
        }

        const auto *override = take_override(instruction.id());
        if(instruction.kind() == InstructionKind::Snapshot)
            return Status::ok();

        std::optional<uint32_t> reused_operand;
        absl::InlinedVector<const ProgramValueUseConstraint *, 8> inputs;
        if(override)
        {
            if(override->result_override() &&
               override->result_override()->requirement.kind() ==
                   Kind::SameAsInput)
                reused_operand =
                    override->result_override()->requirement.input_index();
            if(!override->input_overrides().empty())
                inputs.resize(instruction.operand_count(), nullptr);
            for(const auto &input: override->input_overrides())
                inputs[input.operand_index] = &input;
        }

        const auto &metadata = instruction_kind_metadata(instruction.kind());
        const bool forwarding = metadata.result_definition_kind ==
                                ResultDefinitionKind::ForwardingDef;
        std::optional<LiveRangeId> forwarded;
        std::optional<LiveRangeOccurrence> reused_source;
        // Aliases can put a later operand on the same range as an earlier
        // one. Append in phase order so recorded occurrence indices stay valid.
        for(AccessTiming phase: {AccessTiming::Early, AccessTiming::Late})
        {
            bool snapshot = false;
            visit_operand_references(
                instruction, [&](uint32_t index, OperandClass cls,
                                 ValueRepresentationRequirement expected,
                                 InstructionId definition) {
                    if(cls == OperandClass::Snapshot)
                    {
                        snapshot = true;
                        return;
                    }
                    const auto *input =
                        inputs.empty() ? nullptr : inputs[index];
                    const AccessTiming timing = effective_input_timing(
                        index, input ? input->timing : AccessTiming::Early,
                        reused_operand);
                    if(timing != phase)
                        return;
                    const auto representation = graph_.storage()
                                                    ->instruction(definition)
                                                    .value_representation();
                    if(!representation_matches(expected, representation))
                        fatal("JIT operand has an incompatible value "
                              "representation");
                    const auto endpoint =
                        use(definition,
                            phase == AccessTiming::Early ? position
                                                         : late(position),
                            OccurrenceAnchor::operand(instruction.id(), index),
                            input ? requirement_for(input->requirement)
                                  : LocationRequirement::any_register());
                    if(reused_operand == index)
                        reused_source = endpoint;
                    if(forwarding && index == 0)
                    {
                        if(representation != instruction.value_representation())
                            fatal("JIT forwarding definition changes value "
                                  "representation");
                        forwarded = endpoint.range;
                    }
                });
            if(snapshot)
                return Status::error(
                    RegisterAllocationError::UnsupportedSnapshotConsumer);
        }

        if(override)
            scan_reservations(*override, position);

        if(instruction.result_class() != ResultClass::ProgramValue)
            return Status::ok();
        if(forwarding)
        {
            if(!forwarded || metadata.fixed_operand_count == 0)
                fatal("JIT forwarding definition has no fixed ProgramValue "
                      "operand 0");
            map_program_value(instruction.id(), *forwarded);
        }
        else
        {
            if(metadata.result_definition_kind != ResultDefinitionKind::Def)
                fatal("JIT ProgramValue result has no definition");
            if(reused_operand)
            {
                if(!reused_source)
                    fatal("JIT SameAsInput has no scanned input occurrence");
                const auto destination =
                    define(instruction, late(position),
                           LocationRequirement::any_register());
                result_.scan.connections.push_back(
                    {*reused_source, destination,
                     result_.frequencies.back().frequency});
                return Status::ok();
            }
            const ResultConstraint result_constraint =
                override && override->result_override()
                    ? *override->result_override()
                    : default_result_constraint(
                          instruction.value_representation());
            define(instruction,
                   result_constraint.timing == AccessTiming::Early
                       ? position
                       : late(position),
                   requirement_for(result_constraint.requirement));
        }
        return Status::ok();
    }

    void LiveRangeScanner::begin_block(const Block &block,
                                       BlockPositions positions)
    {
        value_ranges_.clear();
        append_frequency(result_.frequencies, positions.start,
                         block_frequency(block.loop_depth()));
        for(Instruction parameter: block.parameters())
        {
            const auto *override = take_override(parameter.id());
            if(override && (!override->temporaries().empty() ||
                            !override->clobbers().empty()))
                fatal(
                    "JIT block parameters cannot have temporaries or clobbers");

            LocationRequirement requirement =
                LocationRequirement::any_location();
            if(&block == graph_.normal_entry_block())
                requirement = LocationRequirement::any_register();
            if(override && override->result_override())
                requirement =
                    requirement_for(override->result_override()->requirement);
            const auto endpoint =
                define(parameter, positions.parameters(), requirement);
            if(!parameters_.emplace(parameter.id(), endpoint).second)
                fatal("duplicate JIT block parameter");
        }
    }

    void LiveRangeScanner::scan_edge_arguments(const Block &block,
                                               Position exit)
    {
        for(const BlockEdge *edge: block.block_successor_edges())
        {
            const uint64_t frequency =
                std::min(result_.frequencies.back().frequency,
                         block_frequency(edge->target()->loop_depth()));
            const auto &args = edge->arguments();
            const auto &targets = edge->target()->parameter_ids();
            assert(args.size() == targets.size());
            for(size_t i = 0; i < args.size(); ++i)
            {
                const auto source =
                    use(args[i].instruction_id(), exit,
                        OccurrenceAnchor::edge_argument(edge->id(), i),
                        LocationRequirement::any_location());
                // A forward target may not have a range yet.
                arguments_.push_back({source, targets[i], frequency});
            }
        }
    }

    void LiveRangeScanner::connect_edges()
    {
        auto &connections = result_.scan.connections;
        connections.reserve(connections.size() + arguments_.size());
        for(const EdgeArgument &argument: arguments_)
        {
            const auto it = parameters_.find(argument.parameter);
            if(it == parameters_.end())
                fatal("JIT edge targets an unknown block parameter");
            connections.push_back(
                {argument.source, it->second, argument.frequency});
        }
    }
}  // namespace cl::jit::regalloc
