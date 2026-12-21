#include "runner.h"

#include <absl/container/flat_hash_set.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace cl::jit::differential
{
    namespace
    {
        using Json = nlohmann::json;

        enum class Arm
        {
            Unconditional,
            True,
            False
        };
        struct HelperId
        {
            uint64_t source;
            Arm arm;
        };
        using SymbolicBlockId = std::variant<uint64_t, HelperId>;

        Json block_id(const SymbolicBlockId &id)
        {
            if(auto *original = std::get_if<uint64_t>(&id))
                return *original;
            const auto &helper = std::get<HelperId>(id);
            auto name = helper.arm == Arm::Unconditional ? "unconditional"
                        : helper.arm == Arm::True        ? "true"
                                                         : "false";
            return Json::array({helper.source, name});
        }

        // Independent of production composition. A parallel phase can change
        // the origin once, even when the source is also a destination.
        PhysicalLocation origin(const Sequence &phases, PhysicalLocation loc)
        {
            for(auto it = phases.rbegin(); it != phases.rend(); ++it)
            {
                for(const auto &transfer: *it)
                {
                    if(transfer.destination == loc)
                    {
                        loc = transfer.source;
                        break;
                    }
                }
            }
            return loc;
        }

        bool needs_helper(const Sequence &exit, const Sequence &edge)
        {
            for(auto *part: {&exit, &edge})
            {
                for(const auto &phase: *part)
                {
                    for(const auto &transfer: phase)
                    {
                        auto dst = transfer.destination;
                        if(origin(exit, origin(edge, dst)) != dst)
                            return true;
                    }
                }
            }
            return false;
        }

        std::vector<SymbolicBlockId> block_order(const Fixture &fixture)
        {
            std::vector<SymbolicBlockId> order;
            for(const auto &source: fixture.blocks)
                order.emplace_back(source.id);
            for(const auto &source: fixture.blocks)
            {
                const auto &term = source.terminator;
                for(size_t i = 0; i < term.edges.size(); ++i)
                {
                    if(!needs_helper(term.exit, term.edges[i].transfers))
                        continue;
                    Arm arm = term.edges.size() == 1 ? Arm::Unconditional
                              : i == 0               ? Arm::True
                                                     : Arm::False;
                    order.emplace_back(HelperId{source.id, arm});
                }
            }
            return order;
        }

        std::string register_name(const Fixture &fixture, PhysicalRegister r)
        {
            bool gpr = r.register_class() == RegisterClass::GPR;
            std::string name = gpr ? "x" : "v";
            auto pair = gpr ? fixture.scratch.gpr : fixture.scratch.simd;
            if(r == pair.saved)
                return name + "saved";
            if(r == pair.temporary)
                return name + "temporary";
            return name + std::to_string(r.number());
        }

        std::string stack_name(const Fixture &fixture, StackLocation stack,
                               PhysicalRegister reg)
        {
            for(size_t i = 0; i < fixture.slots.size(); ++i)
            {
                auto slot = fixture.slots[i];
                if(slot.kind() == stack.kind() &&
                   slot.frame_offset() == stack.frame_offset())
                    return (reg.register_class() == RegisterClass::GPR
                                ? "xstack"
                                : "vstack") +
                           std::to_string(i);
            }
            throw std::runtime_error("unmapped stack location");
        }

        Json copy(const Fixture &fixture, Instruction instruction)
        {
            switch(instruction.kind())
            {
                case InstructionKind::RegisterMove:
                    {
                        auto move = instruction.as<RegisterMoveInstruction>();
                        return Json::array(
                            {"mov", register_name(fixture, move.destination()),
                             register_name(fixture, move.source())});
                    }
                case InstructionKind::RegisterLoadStack:
                    {
                        auto load =
                            instruction.as<RegisterLoadStackInstruction>();
                        return Json::array(
                            {"load", register_name(fixture, load.destination()),
                             stack_name(fixture, load.source(),
                                        load.destination())});
                    }
                case InstructionKind::RegisterStoreStack:
                    {
                        auto store =
                            instruction.as<RegisterStoreStackInstruction>();
                        return Json::array(
                            {"store",
                             stack_name(fixture, store.destination(),
                                        store.source()),
                             register_name(fixture, store.source())});
                    }
                default:
                    throw std::runtime_error("unexpected inserted instruction");
            }
        }

        class Projection
        {
        public:
            Projection(const Fixture &fixture, const FixtureInput &input,
                       const MaterializedCFG &output)
                : fixture_(fixture), input_(input), output_(output)
            {
                if(!input.graph->is_published() ||
                   !output.graph->is_published() ||
                   input.graph->ir_level() != IRLevel::MachineSSA ||
                   output.graph->ir_level() != IRLevel::Machine ||
                   input.graph->storage() != output.graph->storage())
                    throw std::runtime_error(
                        "expected published MachineSSA and Machine graphs in "
                        "one session");

                auto order = block_order(fixture);
                auto blocks = output.graph->blocks();
                if(input.graph->blocks().size() != fixture.blocks.size() ||
                   blocks.size() != order.size())
                    throw std::runtime_error("unexpected block count");

                absl::flat_hash_set<uint64_t> serials;
                for(auto *source: input.graph->blocks())
                {
                    serials.insert(source->serial().value());
                    for(auto id: source->parameter_ids())
                        used_.insert(id);
                    for(auto id: source->instruction_ids())
                        used_.insert(id);
                }
                // Pair by assembly order before looking at any branch target.
                for(size_t i = 0; i < blocks.size(); ++i)
                {
                    if(!serials.insert(blocks[i]->serial().value()).second)
                        throw std::runtime_error(
                            "expected fresh block identity");
                    ids_.emplace(blocks[i], order[i]);
                }
            }

            Json result()
            {
                auto blocks = Json::array();
                auto sources = input_.graph->blocks();
                size_t index = 0;
                for(const Block *block: output_.graph->blocks())
                {
                    const Block *source =
                        index < sources.size() ? sources[index] : nullptr;
                    if(source
                           ? block->parameter_ids() != source->parameter_ids()
                           : !block->parameter_ids().empty())
                        throw std::runtime_error("incorrect block parameters");
                    auto body = Json::array();
                    size_t next = 0;
                    for(size_t i = 0; i + 1 < block->instruction_ids().size();
                        ++i)
                    {
                        auto inst = block->instruction_at(i);
                        if(source &&
                           next + 1 < source->instruction_ids().size() &&
                           inst.id() == source->instruction_ids()[next])
                        {
                            body.push_back(Json::array(
                                {"original",
                                 input_.instruction_ids.at(inst.id())}));
                            ++next;
                        }
                        else
                        {
                            fresh(inst.id());
                            body.push_back(copy(fixture_, inst));
                        }
                    }
                    if(source && next + 1 != source->instruction_ids().size())
                        throw std::runtime_error(
                            "missing original instruction");
                    blocks.push_back(
                        {{"id", block_id(ids_.at(block))},
                         {"body", std::move(body)},
                         {"terminator", terminator(block, source)}});
                    ++index;
                }
                return Json{{"blocks", std::move(blocks)}};
            }

        private:
            void fresh(InstructionId id)
            {
                if(!used_.insert(id).second)
                    throw std::runtime_error(
                        "expected fresh instruction identity");
            }

            Json target(const BlockEdge *edge) const
            {
                return block_id(ids_.at(edge->target()));
            }

            Json terminator(const Block *block, const Block *source)
            {
                auto inst =
                    block->instruction_at(block->instruction_ids().size() - 1);
                auto edges = block->block_successor_edges();
                if(!source)
                {
                    fresh(inst.id());
                    if(inst.kind() != InstructionKind::UnconditionalBranch)
                        throw std::runtime_error(
                            "expected unconditional helper branch");
                    if(!edges[0]->arguments().empty())
                        throw std::runtime_error("unexpected helper arguments");
                    return {{"kind", "unconditional_branch"},
                            {"target", target(edges[0])}};
                }

                auto original = source->instruction_at(
                    source->instruction_ids().size() - 1);
                if(inst.kind() != original.kind())
                    throw std::runtime_error("changed terminator kind");
                if(edges.empty())
                {
                    if(inst.id() != original.id())
                        throw std::runtime_error("changed terminal identity");
                    return {{"kind", "terminal"},
                            {"id", input_.instruction_ids.at(inst.id())}};
                }
                fresh(inst.id());
                if(edges.size() == 2 &&
                   inst.as<ConditionalBranchInstruction>()
                           .condition()
                           .instruction_id() !=
                       original.as<ConditionalBranchInstruction>()
                           .condition()
                           .instruction_id())
                    throw std::runtime_error("changed branch condition");
                auto original_edges = source->block_successor_edges();
                for(size_t i = 0; i < edges.size(); ++i)
                {
                    if(edges[i]->arguments() != original_edges[i]->arguments())
                        throw std::runtime_error("changed edge arguments");
                }
                auto original_id = output_.overlay.original_id(inst.id());
                if(original_id != original.id())
                    throw std::runtime_error("incorrect branch overlay");
                auto id = input_.instruction_ids.at(original_id);
                if(edges.size() == 1)
                    return {{"kind", "unconditional_branch"},
                            {"id", id},
                            {"target", target(edges[0])}};
                return {{"kind", "conditional_branch"},
                        {"id", id},
                        {"true", target(edges[0])},
                        {"false", target(edges[1])}};
            }

            const Fixture &fixture_;
            const FixtureInput &input_;
            const MaterializedCFG &output_;
            absl::flat_hash_map<const Block *, SymbolicBlockId> ids_;
            absl::flat_hash_set<InstructionId> used_;
        };
    }  // namespace

    std::string serialize_result(const Fixture &fixture,
                                 const FixtureInput &input,
                                 const MaterializedCFG &output)
    {
        return Projection(fixture, input, output).result().dump();
    }
}  // namespace cl::jit::differential
