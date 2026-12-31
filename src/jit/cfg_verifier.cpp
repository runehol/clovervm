#include "jit/cfg_verifier.h"

#include "jit/compilation_storage.h"
#include "jit/control_flow_graph.h"
#include "jit/instruction.h"

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cl::jit
{
    namespace
    {
        CfgVerificationResult invalid(std::string message)
        {
            return {false, std::move(message)};
        }

        std::string block_name(const Block *block)
        {
            if(block == nullptr)
            {
                return "null block";
            }
            return "block b" + std::to_string(block->id().value());
        }

        std::string edge_name(const BlockEdge *edge)
        {
            if(edge == nullptr)
            {
                return "null edge";
            }
            return "block edge e" + std::to_string(edge->id().value());
        }

        std::string instruction_name(Instruction instruction)
        {
            return "instruction i" + std::to_string(instruction.id().value());
        }

        std::string side_exit_region_name(SideExitRegionId region)
        {
            return "side-exit region sr" + std::to_string(region.value());
        }

        const char *ir_level_name(IRLevel level)
        {
            switch(level)
            {
                case IRLevel::Semantic:
                    return "Semantic";
                case IRLevel::Core:
                    return "Core";
                case IRLevel::MachineSSA:
                    return "MachineSSA";
                case IRLevel::Machine:
                    return "Machine";
                case IRLevel::Transition:
                    return "Transition";
            }
            assert(false);
            return "unknown";
        }

        size_t expected_successor_count(InstructionKind kind)
        {
            switch(kind)
            {
                case InstructionKind::ConditionalBranch:
                    return 2;
                case InstructionKind::UnconditionalBranch:
                    return 1;
                case InstructionKind::Return:
                case InstructionKind::BareReturn:
                case InstructionKind::ResumeInInterpreter:
                case InstructionKind::ResumeInInterpreterWithSideExit:
                    return 0;
                default:
                    break;
            }
            assert(false);
            return 0;
        }

        CfgVerificationResult
        verify_reference_map(const ControlFlowGraph &graph,
                             Instruction instruction, std::vector<bool> &owned)
        {
            const bool mapped = instruction.has_reference_map();
            if(instruction.may_enter_safepoint() != mapped)
                return invalid(instruction_name(instruction) +
                               " has inconsistent safepoint effect and "
                               "reference map ownership");
            if(!mapped)
                return {true, {}};

            const ReferenceMapId id = instruction.reference_map_id();
            if(id.value() >= owned.size())
                return invalid(instruction_name(instruction) +
                               " has an out-of-range reference map ID");
            if(owned[id.value()])
                return invalid("reference map rm" + std::to_string(id.value()) +
                               " has multiple owners");
            owned[id.value()] = true;

            if(graph.ir_level() == IRLevel::Machine)
            {
                absl::flat_hash_set<ResolvedLocation> seen;
                for(ResolvedLocation location: graph.reference_map(id))
                {
                    if(location.is_register() &&
                       (instruction.kind() != InstructionKind::PollWithRefMap ||
                        location.reg().register_class() != RegisterClass::GPR))
                        return invalid(
                            instruction_name(instruction) +
                            " has an illegal reference map location");
                    if(!seen.insert(location).second)
                        return invalid(
                            instruction_name(instruction) +
                            " has a duplicate reference map location");
                }
            }
            return {true, {}};
        }

        CfgVerificationResult verify_region_owner_binding(
            const ControlFlowGraph &graph, Instruction owner,
            SideExitRegionId region_id, ProgramValueRefRange arguments)
        {
            if(!graph.storage()->owns_side_exit_region(region_id))
            {
                return invalid(instruction_name(owner) +
                               " names a side-exit region outside its "
                               "compilation storage");
            }

            const SideExitRegion &region =
                graph.storage()->side_exit_region(region_id);
            if(arguments.size() != region.parameter_ids().size())
            {
                return invalid(instruction_name(owner) +
                               " has the wrong number of side-exit "
                               "arguments");
            }
            for(size_t index = 0; index < arguments.size(); ++index)
            {
                Instruction argument = graph.storage()->instruction(
                    arguments[index].instruction_id());
                Instruction parameter =
                    graph.storage()->instruction(region.parameter_ids()[index]);
                if(argument.value_representation() !=
                   parameter.value_representation())
                {
                    return invalid(instruction_name(owner) +
                                   " has a side-exit argument with an "
                                   "incompatible representation");
                }
            }
            return {true, {}};
        }

        CfgVerificationResult verify_side_exit_region(
            const ControlFlowGraph &graph, const SideExitRegion &region,
            const absl::flat_hash_set<InstructionId> &graph_instructions)
        {
            // Materialization reuses the original MachineSSA side-exit regions.
            IRLevel region_level = graph.ir_level() == IRLevel::Machine
                                       ? IRLevel::MachineSSA
                                       : graph.ir_level();
            std::string region_name = side_exit_region_name(region.id());
            if(region.instruction_ids().empty())
            {
                return invalid(region_name + " has no instructions");
            }

            absl::flat_hash_set<InstructionId> parameters;
            for(InstructionId id: region.parameter_ids())
            {
                Instruction parameter = graph.storage()->instruction(id);
                if(parameter.is_poisoned())
                {
                    return invalid(region_name + " contains poisoned " +
                                   instruction_name(parameter));
                }
                if(!is_block_parameter_kind(parameter.kind()))
                {
                    return invalid(instruction_name(parameter) + " in " +
                                   region_name +
                                   " is not a parameter instruction");
                }
                if(!instruction_kind_is_allowed_at(parameter.kind(),
                                                   region_level))
                {
                    return invalid(instruction_name(parameter) +
                                   " is not legal in " +
                                   ir_level_name(region_level) + " IR");
                }
                if(graph_instructions.contains(id))
                {
                    return invalid(instruction_name(parameter) + " in " +
                                   region_name +
                                   " also belongs to the control-flow graph");
                }
                if(!parameters.insert(id).second)
                {
                    return invalid(region_name +
                                   " contains one parameter more than once");
                }
            }

            absl::flat_hash_set<InstructionId> body;
            for(InstructionId id: region.instruction_ids())
            {
                Instruction instruction = graph.storage()->instruction(id);
                if(instruction.is_poisoned())
                {
                    return invalid(region_name + " contains poisoned " +
                                   instruction_name(instruction));
                }
                if(is_block_parameter_kind(instruction.kind()))
                {
                    return invalid(instruction_name(instruction) + " in " +
                                   region_name +
                                   " is a parameter in the instruction list");
                }
                if(!instruction_kind_is_allowed_at(instruction.kind(),
                                                   region_level))
                {
                    return invalid(instruction_name(instruction) +
                                   " is not legal in " +
                                   ir_level_name(region_level) + " IR");
                }
                if(instruction.may_enter_safepoint())
                    return invalid(instruction_name(instruction) +
                                   " may enter a safepoint in " + region_name);
                if(graph_instructions.contains(id))
                {
                    return invalid(instruction_name(instruction) + " in " +
                                   region_name +
                                   " also belongs to the control-flow graph");
                }
                if(parameters.contains(id))
                {
                    return invalid(instruction_name(instruction) + " in " +
                                   region_name +
                                   " is both a parameter and body "
                                   "instruction");
                }
                if(!body.insert(id).second)
                {
                    return invalid(region_name +
                                   " contains one instruction more than once");
                }
            }

            Instruction final_instruction =
                graph.storage()->instruction(region.instruction_ids().back());
            if(final_instruction.kind() != InstructionKind::ExitToInterpreter)
            {
                return invalid(region_name +
                               " does not end in ExitToInterpreter");
            }

            absl::flat_hash_set<InstructionId> available = parameters;
            for(size_t index = 0; index < region.instruction_ids().size();
                ++index)
            {
                Instruction instruction = graph.storage()->instruction(
                    region.instruction_ids()[index]);
                if(index + 1 != region.instruction_ids().size() &&
                   instruction.kind() == InstructionKind::ExitToInterpreter)
                {
                    return invalid(region_name +
                                   " contains ExitToInterpreter before its "
                                   "final instruction");
                }

                std::string reference_error;
                visit_operand_references(
                    instruction,
                    [&](uint32_t, OperandClass operand_class,
                        ValueRepresentationRequirement required_representation,
                        InstructionId definition_id) {
                        if(!reference_error.empty())
                        {
                            return;
                        }
                        if(operand_class != OperandClass::ProgramValue)
                        {
                            reference_error =
                                instruction_name(instruction) + " in " +
                                region_name +
                                " has a non-program-value operand";
                            return;
                        }
                        Instruction def =
                            graph.storage()->instruction(definition_id);
                        if(!available.contains(def.id()))
                        {
                            reference_error = instruction_name(instruction) +
                                              " in " + region_name +
                                              " references " +
                                              instruction_name(def) +
                                              " outside the region or before "
                                              "its definition";
                            return;
                        }
                        if(!representation_matches(required_representation,
                                                   def.value_representation()))
                        {
                            reference_error =
                                instruction_name(instruction) + " in " +
                                region_name +
                                " has a program-value operand with an "
                                "incompatible representation";
                        }
                    });
                if(!reference_error.empty())
                {
                    return invalid(std::move(reference_error));
                }
                available.insert(instruction.id());
            }

            return {true, {}};
        }
    }  // namespace

    CfgVerificationResult
    verify_reference_map_areas(const ControlFlowGraph &graph,
                               std::span<const UnresolvedReferenceMap> maps)
    {
        assert(maps.size() == graph.reference_map_count());
        if(maps.empty())
            return {true, {}};

        for(const Block *block: graph.blocks())
        {
            for(Instruction instruction: block->instructions())
            {
                if(!instruction.has_reference_map())
                    continue;
                const auto id = instruction.reference_map_id();
                for(PhysicalLocation location: maps[id.value()].locations)
                {
                    if(!location.is_stack())
                        continue;
                    const auto area = location.stack().kind();
                    if(area == StackLocationKind::FrameHeader ||
                       (area == StackLocationKind::OutgoingCallArgument &&
                        instruction.kind() != InstructionKind::PollWithRefMap))
                        return invalid(
                            instruction_name(instruction) +
                            " has an illegal reference map stack area");
                }
            }
        }
        return {true, {}};
    }

    CfgVerificationResult verify_cfg(const ControlFlowGraph &graph)
    {
        const std::vector<Block *> &blocks = graph.blocks();
        if(blocks.empty())
        {
            return invalid("control-flow graph has no blocks");
        }
        if(graph.normal_entry_block() == nullptr)
        {
            return invalid("control-flow graph has no entry block");
        }
        if(graph.normal_entry_block() != blocks.front())
        {
            return invalid("control-flow graph entry is not its first block");
        }

        absl::flat_hash_set<const Block *> block_set;
        for(const Block *block: blocks)
        {
            if(block == nullptr)
            {
                return invalid(
                    "control-flow graph block order contains a null block");
            }
            if(!block_set.insert(block).second)
            {
                return invalid(block_name(block) +
                               " occurs more than once in graph block order");
            }
        }
        absl::flat_hash_set<const Block *> entry_set;
        for(const Block *entry: graph.entry_blocks())
        {
            if(block_set.find(entry) == block_set.end())
            {
                return invalid("control-flow graph entry does not belong to "
                               "the graph");
            }
            if(!entry_set.insert(entry).second)
            {
                return invalid("control-flow graph contains a duplicate entry "
                               "block");
            }
        }

        const bool machine_level = graph.ir_level() == IRLevel::MachineSSA ||
                                   graph.ir_level() == IRLevel::Machine;
        if(!machine_level && graph.reference_map_count() != 0)
            return invalid("reference maps require MachineSSA or Machine IR");
        if(graph.ir_level() == IRLevel::MachineSSA)
        {
            for(size_t i = 0; i < graph.reference_map_count(); ++i)
                if(!graph
                        .reference_map(ReferenceMapId(static_cast<uint32_t>(i)))
                        .empty())
                    return invalid("MachineSSA reference maps must be empty");
        }

        std::vector<bool> owned_maps(graph.reference_map_count());
        absl::flat_hash_set<InstructionId> instruction_set;
        absl::flat_hash_set<SideExitRegionId> referenced_side_exit_regions;
        std::vector<SideExitRegionId> side_exit_region_order;
        absl::flat_hash_map<const BlockEdge *, size_t> outgoing_edge_uses;
        for(const Block *block: blocks)
        {
            InstructionRange parameters = block->parameters();
            for(Instruction parameter: parameters)
            {
                if(parameter.is_poisoned())
                {
                    return invalid(block_name(block) + " contains poisoned " +
                                   instruction_name(parameter));
                }
                if(!is_block_parameter_kind(parameter.kind()))
                {
                    return invalid(instruction_name(parameter) + " in " +
                                   block_name(block) +
                                   " is not a block-parameter instruction");
                }
                if(!instruction_kind_is_allowed_at(parameter.kind(),
                                                   graph.ir_level()))
                {
                    return invalid(instruction_name(parameter) +
                                   " is not legal in " +
                                   ir_level_name(graph.ir_level()) + " IR");
                }
                if(!instruction_set.insert(parameter.id()).second)
                {
                    return invalid(instruction_name(parameter) +
                                   " belongs to more than one instruction "
                                   "position");
                }
            }

            InstructionRange instructions = block->instructions();
            if(instructions.empty())
            {
                return invalid(block_name(block) + " has no instructions");
            }

            for(size_t index = 0; index < instructions.size(); ++index)
            {
                Instruction instruction = instructions[index];
                if(instruction.is_poisoned())
                {
                    return invalid(block_name(block) + " contains poisoned " +
                                   instruction_name(instruction));
                }
                if(is_block_parameter_kind(instruction.kind()))
                {
                    return invalid(instruction_name(instruction) + " in " +
                                   block_name(block) +
                                   " is a block parameter in the instruction "
                                   "list");
                }
                if(!instruction_kind_is_allowed_at(instruction.kind(),
                                                   graph.ir_level()))
                {
                    return invalid(instruction_name(instruction) +
                                   " is not legal in " +
                                   ir_level_name(graph.ir_level()) + " IR");
                }
                if(!instruction_set.insert(instruction.id()).second)
                {
                    return invalid(instruction_name(instruction) +
                                   " belongs to more than one instruction "
                                   "position");
                }
                if(machine_level)
                {
                    CfgVerificationResult verification =
                        verify_reference_map(graph, instruction, owned_maps);
                    if(!verification.valid)
                        return verification;
                }
                switch(CL_JIT_INSTRUCTION_MATCH(instruction))
                {
                    CL_JIT_INSTRUCTION_CASE(RegisterMove, move)
                    {
                        if(!valid_physical_register_attribute(move.slot(0)) ||
                           !valid_physical_register_attribute(move.slot(1)))
                        {
                            return invalid(
                                instruction_name(move) +
                                " has an invalid register attribute");
                        }
                        if(move.destination().register_class() !=
                           move.source().register_class())
                        {
                            return invalid(instruction_name(move) +
                                           " moves between register classes");
                        }
                        break;
                    }
                    CL_JIT_INSTRUCTION_KIND_CASE(RegisterLoadStack)
                    CL_JIT_INSTRUCTION_KIND_CASE(RegisterStoreStack)
                    {
                        if(!valid_physical_register_attribute(
                               instruction.slot(1)))
                        {
                            return invalid(
                                instruction_name(instruction) +
                                " has an invalid register attribute");
                        }
                        break;
                    }
                    default:
                        break;
                }
                if(instruction.has_side_exit())
                {
                    const SideExitRegionId region =
                        instruction.side_exit_region();
                    CfgVerificationResult verification =
                        verify_region_owner_binding(
                            graph, instruction, region,
                            instruction.side_exit_arguments());
                    if(!verification.valid)
                        return verification;
                    if(referenced_side_exit_regions.insert(region).second)
                        side_exit_region_order.push_back(region);
                }
                bool is_last = index + 1 == instructions.size();
                if(is_last && !instruction.is_block_terminator())
                {
                    return invalid(block_name(block) +
                                   " does not end in a block terminator");
                }
                if(!is_last && instruction.is_block_terminator())
                {
                    return invalid(block_name(block) +
                                   " contains a block terminator before its "
                                   "final instruction");
                }
            }

            TerminatorInstruction terminator(instructions.back());
            TerminatorInstruction::BlockSuccessorEdges successors =
                terminator.block_successor_edges();
            size_t expected = expected_successor_count(terminator.kind());
            if(successors.size() != expected)
            {
                return invalid(block_name(block) +
                               " terminator has the wrong number of block "
                               "successor edges");
            }
            if(terminator.kind() == InstructionKind::ConditionalBranch &&
               successors[0] == successors[1])
            {
                return invalid(block_name(block) +
                               " conditional branch reuses one block edge for "
                               "both semantic arms");
            }

            for(const BlockEdge *edge: successors)
            {
                if(edge == nullptr)
                {
                    return invalid(block_name(block) +
                                   " terminator contains a null block edge");
                }
                if(edge->source() != block)
                {
                    return invalid(edge_name(edge) + " names " +
                                   block_name(edge->source()) +
                                   " as its source but is referenced by " +
                                   block_name(block));
                }
                if(block_set.find(edge->target()) == block_set.end())
                {
                    return invalid(edge_name(edge) + " targets " +
                                   block_name(edge->target()) +
                                   " outside the control-flow graph");
                }

                size_t &outgoing_use_count = outgoing_edge_uses[edge];
                ++outgoing_use_count;
                if(outgoing_use_count != 1)
                {
                    return invalid(edge_name(edge) +
                                   " is referenced by more than one source "
                                   "terminator position");
                }

                size_t incoming_count = size_t(std::count(
                    edge->target()->predecessor_edges().begin(),
                    edge->target()->predecessor_edges().end(), edge));
                if(incoming_count != 1)
                {
                    return invalid(edge_name(edge) + " occurs " +
                                   std::to_string(incoming_count) +
                                   " times in its target predecessor index");
                }
            }
        }

        for(SideExitRegionId region_id: side_exit_region_order)
        {
            CfgVerificationResult region_verification = verify_side_exit_region(
                graph, graph.storage()->side_exit_region(region_id),
                instruction_set);
            if(!region_verification.valid)
            {
                return region_verification;
            }
        }

        for(const Block *block: blocks)
        {
            absl::flat_hash_set<const BlockEdge *> predecessor_set;
            for(const BlockEdge *edge: block->predecessor_edges())
            {
                if(edge == nullptr)
                {
                    return invalid(block_name(block) +
                                   " predecessor index contains a null edge");
                }
                if(!predecessor_set.insert(edge).second)
                {
                    return invalid(edge_name(edge) +
                                   " occurs more than once "
                                   "in " +
                                   block_name(block) + " predecessor index");
                }
                if(edge->target() != block)
                {
                    return invalid(edge_name(edge) + " occurs in " +
                                   block_name(block) +
                                   " predecessor index but targets " +
                                   block_name(edge->target()));
                }
                if(block_set.find(edge->source()) == block_set.end())
                {
                    return invalid(edge_name(edge) + " has source " +
                                   block_name(edge->source()) +
                                   " outside the control-flow graph");
                }

                auto outgoing_use = outgoing_edge_uses.find(edge);
                if(outgoing_use == outgoing_edge_uses.end() ||
                   outgoing_use->second != 1)
                {
                    return invalid(edge_name(edge) + " in " +
                                   block_name(block) +
                                   " predecessor index is not referenced once "
                                   "by its source terminator");
                }
            }
        }

        for(const Block *block: blocks)
        {
            for(const BlockEdge *edge: block->block_successor_edges())
            {
                if(graph.ir_level() == IRLevel::Machine)
                {
                    // Copies implement parameter passing. Outgoing arguments
                    // still name source-local uses, checked below.
                    continue;
                }
                const std::vector<ProgramValueRef> &arguments =
                    edge->arguments();
                InstructionRange parameters = edge->target()->parameters();
                if(arguments.size() != parameters.size())
                {
                    return invalid(edge_name(edge) + " supplies " +
                                   std::to_string(arguments.size()) +
                                   " arguments for " +
                                   std::to_string(parameters.size()) +
                                   " target parameters");
                }
                for(size_t index = 0; index < arguments.size(); ++index)
                {
                    Instruction argument = graph.storage()->instruction(
                        arguments[index].instruction_id());
                    if(argument.value_representation() !=
                       parameters[index].value_representation())
                    {
                        return invalid(edge_name(edge) + " argument " +
                                       std::to_string(index) +
                                       " has an incompatible value "
                                       "representation for its target "
                                       "parameter");
                    }
                }
            }
        }

        for(const Block *block: blocks)
        {
            absl::flat_hash_set<InstructionId> available_definitions;
            for(Instruction parameter: block->parameters())
            {
                available_definitions.insert(parameter.id());
            }

            for(Instruction instruction: block->instructions())
            {
                std::string reference_error;
                visit_operand_references(
                    instruction,
                    [&](uint32_t, OperandClass operand_class,
                        ValueRepresentationRequirement required_representation,
                        InstructionId definition_id) {
                        Instruction def =
                            graph.storage()->instruction(definition_id);
                        if(!reference_error.empty())
                        {
                            return;
                        }
                        if(available_definitions.find(def.id()) ==
                           available_definitions.end())
                        {
                            reference_error = instruction_name(instruction) +
                                              " in " + block_name(block) +
                                              " references " +
                                              instruction_name(def) +
                                              " outside its block or before "
                                              "its definition";
                            return;
                        }
                        if(static_cast<uint8_t>(operand_class) !=
                           static_cast<uint8_t>(def.result_class()))
                        {
                            reference_error =
                                instruction_name(instruction) +
                                " has an operand with an incompatible result "
                                "class";
                            return;
                        }
                        if(operand_class == OperandClass::ProgramValue &&
                           !representation_matches(required_representation,
                                                   def.value_representation()))
                        {
                            reference_error =
                                instruction_name(instruction) +
                                " has a program-value operand with an "
                                "incompatible representation";
                        }
                    });
                if(!reference_error.empty())
                {
                    return invalid(std::move(reference_error));
                }
                available_definitions.insert(instruction.id());
            }

            for(const BlockEdge *edge: block->block_successor_edges())
            {
                const std::vector<ProgramValueRef> &arguments =
                    edge->arguments();
                for(size_t index = 0; index < arguments.size(); ++index)
                {
                    Instruction def = graph.storage()->instruction(
                        arguments[index].instruction_id());
                    if(!available_definitions.contains(def.id()))
                    {
                        return invalid(edge_name(edge) + " argument " +
                                       std::to_string(index) + " references " +
                                       instruction_name(def) +
                                       " outside its source block or after "
                                       "the edge");
                    }
                }
            }
        }

        return {true, {}};
    }

}  // namespace cl::jit
