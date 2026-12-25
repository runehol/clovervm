#include "jit/materializer_composition.h"

#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr auto gpr = RegisterClass::GPR;
        const auto x1 = PhysicalLocation::reg({gpr, 1});
        const auto x2 = PhysicalLocation::reg({gpr, 2});
        const auto x3 = PhysicalLocation::reg({gpr, 3});
        const auto slot =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -40});
        const std::array spill{Transfer{AllocationType::GPR64Raw, x2, slot}};
        const std::array fixed_copy{
            Transfer{AllocationType::GPR64Raw, slot, x1}};

        struct FixtureSchedule
        {
            const Block *source;
            InstructionId terminator;
            const BlockEdge *taken;
            const BlockEdge *other;

            TransferSequence entry(const Block *block) const
            {
                return block == source ? TransferSequence{spill}
                                       : TransferSequence{};
            }

            TransferSequence before(InstructionId id) const
            {
                return id == terminator ? TransferSequence{spill, fixed_copy}
                                        : TransferSequence{};
            }

            TransferSequence exit(const Block *block) const
            {
                return block == source ? TransferSequence{fixed_copy}
                                       : TransferSequence{};
            }

            TransferSequence edge(const BlockEdge *arm) const
            {
                if(arm == taken)
                {
                    return TransferSequence{spill};
                }
                return arm == other ? TransferSequence{fixed_copy}
                                    : TransferSequence{};
            }
        };

        static_assert(TransferSchedule<FixtureSchedule>);
    }  // namespace

    TEST(JitTransferSchedule, ReturnedSequencesOwnTheirPhaseDescriptors)
    {
        auto query = []() -> TransferSequence {
            ParallelTransfer regular = spill;
            ParallelTransfer fixed = fixed_copy;
            return {regular, fixed};
        };

        const auto before = query();
        const std::array forward{Transfer{AllocationType::GPR64Raw, x1, x3}};
        auto combined = before;
        {
            const TransferSequence suffix{forward};
            combined.insert(combined.end(), suffix.begin(), suffix.end());
        }

        ASSERT_EQ(2u, before.size());
        ASSERT_EQ(3u, combined.size());
        EXPECT_EQ(spill.data(), combined[0].data());
        EXPECT_EQ(fixed_copy.data(), combined[1].data());
        EXPECT_EQ(forward.data(), combined[2].data());
        EXPECT_EQ((std::vector<Transfer>{{AllocationType::GPR64Raw, x2, slot},
                                         {AllocationType::GPR64Raw, x2, x1}}),
                  materializer::compose_transfers(before));
        EXPECT_EQ((std::vector<Transfer>{{AllocationType::GPR64Raw, x2, slot},
                                         {AllocationType::GPR64Raw, x2, x1},
                                         {AllocationType::GPR64Raw, x2, x3}}),
                  materializer::compose_transfers(combined));
    }

    TEST(JitTransferSchedule,
         BorrowsTransfersByPointAndDistinguishesEqualTargets)
    {
        CompilationSession session{test::compiler_thread()};
        GraphBuilder builder(session, IRLevel::Core);
        Block *source = builder.emplace_block();
        Block *target = builder.emplace_block();
        auto condition =
            builder.emplace_parameter<ParameterInstruction>(source);
        std::array arguments{ProgramValueRef(condition)};
        auto *taken = builder.make_block_edge(source, target, arguments);
        auto *other = builder.make_block_edge(source, target, arguments);
        auto branch = builder.emplace_instruction<ConditionalBranchInstruction>(
            source, TaggedValueRef(condition), taken, other);
        auto value = builder.emplace_parameter<ParameterInstruction>(target);
        auto result = builder.emplace_instruction<BareReturnInstruction>(
            target, TaggedValueRef(value));
        builder.finalize();

        const FixtureSchedule schedule{source, branch.id(), taken, other};
        ASSERT_EQ(1u, schedule.entry(source).size());
        ASSERT_EQ(1u, schedule.exit(source).size());
        ASSERT_EQ(1u, schedule.edge(taken).size());
        ASSERT_EQ(1u, schedule.edge(other).size());
        EXPECT_EQ(spill.data(), schedule.entry(source).front().data());
        EXPECT_EQ(fixed_copy.data(), schedule.exit(source).front().data());
        EXPECT_EQ(spill.data(), schedule.edge(taken).front().data());
        EXPECT_EQ(fixed_copy.data(), schedule.edge(other).front().data());
        EXPECT_EQ(
            (std::vector<Transfer>{{AllocationType::GPR64Raw, x2, slot},
                                   {AllocationType::GPR64Raw, x2, x1}}),
            materializer::compose_transfers(schedule.before(branch.id())));
        EXPECT_TRUE(schedule.entry(target).empty());
        EXPECT_TRUE(schedule.exit(target).empty());
        EXPECT_TRUE(schedule.before(result.id()).empty());
    }
}  // namespace cl::jit
