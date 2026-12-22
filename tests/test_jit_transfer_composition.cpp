#include "jit/transfer_composition.h"

#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr auto gpr = RegisterClass::GPR;
        constexpr auto simd = RegisterClass::SIMD;
        const auto x1 = PhysicalLocation::reg({gpr, 1});
        const auto x2 = PhysicalLocation::reg({gpr, 2});
        const auto x3 = PhysicalLocation::reg({gpr, 3});
        const auto x4 = PhysicalLocation::reg({gpr, 4});
        const auto v1 = PhysicalLocation::reg({simd, 1});
        const auto slot =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -5});
        const auto local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -1});

        // Execute forwards from distinct initial values, reading each phase
        // from a snapshot. This also checks locations left untouched.
        auto effects(RegisterClass cls, const TransferSequence &phases)
        {
            const std::array locations{x1, x2, x3, x4, v1, slot, local};
            auto values = locations;
            auto index = [&](PhysicalLocation location) {
                return std::ranges::find(locations, location) -
                       locations.begin();
            };
            for(ParallelTransfer phase: phases)
            {
                const auto before = values;
                for(const Transfer &transfer: phase)
                {
                    if(register_class(transfer.type) == cls)
                    {
                        values.at(index(transfer.destination)) =
                            before.at(index(transfer.source));
                    }
                }
            }
            return values;
        }

        void check(RegisterClass cls, const TransferSequence &phases,
                   const std::vector<Transfer> &expected)
        {
            const auto result = compose_transfers(cls, phases);
            EXPECT_EQ(expected, result);
            const TransferSequence composed{result};
            EXPECT_EQ(effects(cls, phases), effects(cls, composed));
        }

        const std::array swap_phase{Transfer{AllocationType::GPR64, x2, x1},
                                    Transfer{AllocationType::GPR64, x1, x2}};
        const std::array spill{Transfer{AllocationType::GPR64, x2, slot}};
        const std::array fixed_copy{Transfer{AllocationType::GPR64, slot, x1}};
    }  // namespace

    TEST(JitTransferComposition, RemovesIdentitiesAndCancellingSwaps)
    {
        const std::array identities{
            Transfer{AllocationType::GPR64, x1, x1},
            Transfer{AllocationType::GPR64, slot, slot}};
        check(gpr, {}, {});
        check(gpr, {identities}, {});
        check(gpr, {swap_phase, swap_phase}, {});
    }

    TEST(JitTransferComposition, FansOutAfterSimultaneousSwap)
    {
        const std::array fan_out{Transfer{AllocationType::GPR64, x2, x3},
                                 Transfer{AllocationType::GPR64, x2, x1}};
        check(
            gpr, {swap_phase, fan_out},
            {{AllocationType::GPR64, x1, x2}, {AllocationType::GPR64, x1, x3}});
    }

    TEST(JitTransferComposition, KeepsFirstPositionAfterRestore)
    {
        const std::array restore{Transfer{AllocationType::GPR64, x2, x1}};
        const std::array rewrite{Transfer{AllocationType::GPR64, x4, x2},
                                 Transfer{AllocationType::GPR64, x3, x1}};
        check(
            gpr, {swap_phase, restore, rewrite},
            {{AllocationType::GPR64, x3, x1}, {AllocationType::GPR64, x4, x2}});
    }

    TEST(JitTransferComposition, FixedOperandReadsSpill)
    {
        check(gpr, {spill, fixed_copy},
              {{AllocationType::GPR64, x2, slot},
               {AllocationType::GPR64, x2, x1}});
    }

    TEST(JitTransferComposition, SeparatesClassesAndUsesFrameOffsetIdentity)
    {
        const auto alias = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, -1});
        const std::array first{Transfer{AllocationType::SIMD64, slot, v1},
                               Transfer{AllocationType::GPR64, x1, local}};
        const std::array second{Transfer{AllocationType::GPR64, alias, x2},
                                Transfer{AllocationType::SIMD64, v1, slot}};
        check(gpr, {first, {}, second},
              {{AllocationType::GPR64, x1, local},
               {AllocationType::GPR64, x1, x2}});
        check(simd, {first, {}, second}, {{AllocationType::SIMD64, slot, v1}});
        const std::array stack_copy{
            Transfer{AllocationType::SIMD64, slot, local}};
        check(simd, {stack_copy}, {{AllocationType::SIMD64, slot, local}});
        check(gpr, {stack_copy}, {});
    }

    namespace
    {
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

    TEST(JitTransferComposition, ReturnedSequencesOwnTheirPhaseDescriptors)
    {
        auto query = []() -> TransferSequence {
            ParallelTransfer regular = spill;
            ParallelTransfer fixed = fixed_copy;
            return {regular, fixed};
        };

        const auto before = query();
        const std::array forward{Transfer{AllocationType::GPR64, x1, x3}};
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
        check(gpr, before,
              {{AllocationType::GPR64, x2, slot},
               {AllocationType::GPR64, x2, x1}});
        check(gpr, combined,
              {{AllocationType::GPR64, x2, slot},
               {AllocationType::GPR64, x2, x1},
               {AllocationType::GPR64, x2, x3}});
    }

    TEST(JitTransferComposition,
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
        EXPECT_EQ((std::vector<Transfer>{{AllocationType::GPR64, x2, slot},
                                         {AllocationType::GPR64, x2, x1}}),
                  compose_transfers(gpr, schedule.before(branch.id())));
        EXPECT_TRUE(schedule.entry(target).empty());
        EXPECT_TRUE(schedule.exit(target).empty());
        EXPECT_TRUE(schedule.before(result.id()).empty());
    }
}  // namespace cl::jit
