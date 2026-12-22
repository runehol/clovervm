#include "runner.h"

#include "jit/graph_builder.h"

#include <array>
#include <cassert>

namespace cl::jit::differential
{
    namespace
    {
        materializer::TransferSequence borrow(const Sequence &sequence)
        {
            materializer::TransferSequence result;
            result.reserve(sequence.size());
            for(const auto &phase: sequence)
                result.emplace_back(phase);
            return result;
        }
    }  // namespace

    materializer::TransferSequence
    FixtureSchedule::entry(const Block *block) const
    {
        auto it = blocks_.find(block);
        return it == blocks_.end() ? materializer::TransferSequence{}
                                   : borrow(it->second->entry);
    }

    materializer::TransferSequence
    FixtureSchedule::before(InstructionId id) const
    {
        auto it = before_.find(id);
        return it == before_.end() ? materializer::TransferSequence{}
                                   : borrow(*it->second);
    }

    materializer::TransferSequence
    FixtureSchedule::exit(const Block *block) const
    {
        auto it = blocks_.find(block);
        return it == blocks_.end() ? materializer::TransferSequence{}
                                   : borrow(it->second->terminator.exit);
    }

    materializer::TransferSequence
    FixtureSchedule::edge(const BlockEdge *edge) const
    {
        auto it = edges_.find(edge);
        return it == edges_.end() ? materializer::TransferSequence{}
                                  : borrow(*it->second);
    }

    FixtureInput build_input(CompilationSession &session,
                             const Fixture &fixture)
    {
        GraphBuilder builder(session, IRLevel::MachineSSA);
        FixtureInput input{};
        absl::flat_hash_map<uint64_t, Block *> targets;
        for(const auto &source: fixture.blocks)
        {
            Block *block = builder.emplace_block();
            builder.emplace_parameter<ParameterInstruction>(block);
            targets.emplace(source.id, block);
            input.schedule.blocks_.emplace(block, &source);
        }

        auto record = [&](Instruction instruction, const auto &original) {
            input.instruction_ids.emplace(instruction.id(), original.id);
            input.schedule.before_.emplace(instruction.id(), &original.before);
        };
        for(const auto &source: fixture.blocks)
        {
            Block *block = targets.at(source.id);
            for(const auto &i: source.body)
            {
                record(builder.emplace_instruction<ConstInstruction>(
                           block, Value::None()),
                       i);
            }

            auto parameter = block->parameter_at(0).as<ParameterInstruction>();
            auto make_edge = [&](const FixtureEdge &arm) {
                std::array arguments{ProgramValueRef(parameter)};
                auto *edge = builder.make_block_edge(
                    block, targets.at(arm.target), arguments);
                input.schedule.edges_.emplace(edge, &arm.transfers);
                return edge;
            };

            const auto &term = source.terminator;
            if(term.edges.empty())
            {
                record(builder.emplace_instruction<BareReturnInstruction>(
                           block, TaggedValueRef(parameter)),
                       term);
            }
            else if(term.edges.size() == 1)
            {
                record(
                    builder.emplace_instruction<UnconditionalBranchInstruction>(
                        block, make_edge(term.edges[0])),
                    term);
            }
            else
            {
                assert(term.edges.size() == 2);
                auto *true_edge = make_edge(term.edges[0]);
                auto *false_edge = make_edge(term.edges[1]);
                record(
                    builder.emplace_instruction<ConditionalBranchInstruction>(
                        block, TaggedValueRef(parameter), true_edge,
                        false_edge),
                    term);
            }
        }
        input.graph = builder.finalize();
        return input;
    }

    std::string run_fixture(ThreadState &thread, const Fixture &fixture)
    {
        CompilationSession session(thread);
        auto input = build_input(session, fixture);
        auto output = materialize_cfg(session, *input.graph, input.schedule,
                                      fixture.scratch);
        return serialize_result(fixture, input, output);
    }
}  // namespace cl::jit::differential
