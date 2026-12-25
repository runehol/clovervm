#include "jit/materializer_composition.h"

#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>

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
        const ParallelTransfer spill{{AllocationType::GPR64Raw, x2, slot}};
        const ParallelTransfer fixed_copy{{AllocationType::GPR64Raw, slot, x1}};

        struct FixtureSchedule
        {
            BlockId source;
            InstructionId terminator;
            BlockEdgeId taken;
            BlockEdgeId other;

            TransferSequence entry(BlockId block) const
            {
                return block == source ? TransferSequence{spill}
                                       : TransferSequence{};
            }

            TransferSequence before(InstructionId id) const
            {
                return id == terminator ? TransferSequence{spill, fixed_copy}
                                        : TransferSequence{};
            }

            TransferSequence exit(BlockId block) const
            {
                return block == source ? TransferSequence{fixed_copy}
                                       : TransferSequence{};
            }

            TransferSequence edge(BlockEdgeId arm) const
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

    TEST(JitTransferSchedule, CombinedSequencesBorrowOriginalPhases)
    {
        const TransferSequence before{spill, fixed_copy};
        const ParallelTransfer forward{{AllocationType::GPR64Raw, x1, x3}};
        auto combined = before;
        {
            const TransferSequence suffix{forward};
            combined.insert(combined.end(), suffix.begin(), suffix.end());
        }

        ASSERT_EQ(2u, before.size());
        ASSERT_EQ(3u, combined.size());
        EXPECT_EQ(&spill, &combined[0].get());
        EXPECT_EQ(&fixed_copy, &combined[1].get());
        EXPECT_EQ(&forward, &combined[2].get());
        EXPECT_EQ((ParallelTransfer{{AllocationType::GPR64Raw, x2, slot},
                                    {AllocationType::GPR64Raw, x2, x1}}),
                  materializer::compose_transfers(before));
        EXPECT_EQ((ParallelTransfer{{AllocationType::GPR64Raw, x2, slot},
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

        const FixtureSchedule schedule{source->id(), branch.id(), taken->id(),
                                       other->id()};
        ASSERT_EQ(1u, schedule.entry(source->id()).size());
        ASSERT_EQ(1u, schedule.exit(source->id()).size());
        ASSERT_EQ(1u, schedule.edge(taken->id()).size());
        ASSERT_EQ(1u, schedule.edge(other->id()).size());
        EXPECT_EQ(&spill, &schedule.entry(source->id()).front().get());
        EXPECT_EQ(&fixed_copy, &schedule.exit(source->id()).front().get());
        EXPECT_EQ(&spill, &schedule.edge(taken->id()).front().get());
        EXPECT_EQ(&fixed_copy, &schedule.edge(other->id()).front().get());
        EXPECT_EQ(
            (ParallelTransfer{{AllocationType::GPR64Raw, x2, slot},
                              {AllocationType::GPR64Raw, x2, x1}}),
            materializer::compose_transfers(schedule.before(branch.id())));
        EXPECT_TRUE(schedule.entry(target->id()).empty());
        EXPECT_TRUE(schedule.exit(target->id()).empty());
        EXPECT_TRUE(schedule.before(result.id()).empty());
    }
}  // namespace cl::jit
