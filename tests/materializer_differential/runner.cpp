#include "runner.h"

#include "bytecode/code_object.h"
#include "jit/graph_builder.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>

namespace cl::jit::differential
{
    namespace
    {
        FrameLayout fixture_layout(const Fixture &fixture)
        {
            constexpr int32_t slot_bytes = sizeof(Value);
            int32_t incoming = 0;
            int32_t spills = 0;
            int32_t outgoing = 0;
            for(StackLocation location: fixture.slots)
            {
                const int32_t offset = location.byte_offset();
                if(offset % slot_bytes != 0)
                    throw FormatError("unaligned fixture stack offset");
                const int32_t slot = offset / slot_bytes;
                switch(location.kind())
                {
                    case StackLocationKind::IncomingParameter:
                        if(slot < FrameAboveFpSlots)
                            throw FormatError(
                                "incoming parameter below frame header");
                        incoming =
                            std::max(incoming, slot - FrameAboveFpSlots + 1);
                        break;
                    case StackLocationKind::FrameHeader:
                        if(slot < 0 || slot >= FrameAboveFpSlots)
                            throw FormatError("invalid frame header offset");
                        break;
                    case StackLocationKind::SpillSlot:
                        if(slot >= 0)
                            throw FormatError("spill must be below FP");
                        spills = std::max(spills, -slot);
                        break;
                    case StackLocationKind::OutgoingCallArgument:
                        if(slot < 0)
                            throw FormatError(
                                "negative outgoing argument offset");
                        outgoing = std::max(outgoing, slot + 1);
                        break;
                }
            }
            return FrameLayout(incoming, spills, outgoing);
        }

        TransferSequence borrow(const Sequence &sequence)
        {
            TransferSequence result;
            result.reserve(sequence.size());
            for(const auto &phase: sequence)
                result.emplace_back(phase);
            return result;
        }
    }  // namespace

    TransferSequence FixtureSchedule::entry(BlockId block) const
    {
        auto it = blocks_.find(block);
        return it == blocks_.end() ? TransferSequence{}
                                   : borrow(it->second->entry);
    }

    TransferSequence FixtureSchedule::before(InstructionId id) const
    {
        auto it = before_.find(id);
        return it == before_.end() ? TransferSequence{} : borrow(*it->second);
    }

    TransferSequence FixtureSchedule::exit(BlockId block) const
    {
        auto it = blocks_.find(block);
        return it == blocks_.end() ? TransferSequence{}
                                   : borrow(it->second->terminator.exit);
    }

    TransferSequence FixtureSchedule::edge(BlockEdgeId edge) const
    {
        auto it = edges_.find(edge);
        return it == edges_.end() ? TransferSequence{} : borrow(*it->second);
    }

    FixtureInput build_input(CompilationSession &session,
                             const Fixture &fixture)
    {
        auto builder = GraphBuilder::machine_ssa(session);
        FixtureInput input{fixture_layout(fixture), nullptr, {}, {}};
        absl::flat_hash_map<uint64_t, Block *> targets;
        for(const auto &source: fixture.blocks)
        {
            Block *block = builder.emplace_block();
            builder.emplace_parameter<ParameterInstruction>(block);
            targets.emplace(source.id, block);
            input.schedule.blocks_.emplace(block->id(), &source);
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
                input.schedule.edges_.emplace(edge->id(), &arm.transfers);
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
                                      fixture.scratch, input.frame_layout, {});
        return serialize_result(fixture, input, output);
    }
}  // namespace cl::jit::differential
