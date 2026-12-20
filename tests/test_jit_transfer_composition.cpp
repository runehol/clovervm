#include "jit/transfer_composition.h"

#include "jit/graph_builder.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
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
        auto effects(RegisterClass cls, TransferSequence phases)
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
                    if(transfer.register_class == cls)
                    {
                        values.at(index(transfer.destination)) =
                            before.at(index(transfer.source));
                    }
                }
            }
            return values;
        }

        void check(RegisterClass cls,
                   std::initializer_list<ParallelTransfer> phases,
                   const std::vector<Transfer> &expected)
        {
            const auto result = compose_transfers(cls, phases);
            EXPECT_EQ(expected, result);
            const std::array composed{ParallelTransfer(result)};
            EXPECT_EQ(effects(cls, phases), effects(cls, composed));
        }

        const std::array swap_phase{Transfer{gpr, x2, x1},
                                    Transfer{gpr, x1, x2}};
        const std::array spill{Transfer{gpr, x2, slot}};
        const std::array fixed_copy{Transfer{gpr, slot, x1}};
    }  // namespace

    TEST(JitTransferComposition, RemovesIdentitiesAndCancellingSwaps)
    {
        const std::array identities{Transfer{gpr, x1, x1},
                                    Transfer{gpr, slot, slot}};
        check(gpr, {}, {});
        check(gpr, {identities}, {});
        check(gpr, {swap_phase, swap_phase}, {});
    }

    TEST(JitTransferComposition, FansOutAfterSimultaneousSwap)
    {
        const std::array fan_out{Transfer{gpr, x2, x3}, Transfer{gpr, x2, x1}};
        check(gpr, {swap_phase, fan_out}, {{gpr, x1, x2}, {gpr, x1, x3}});
    }

    TEST(JitTransferComposition, KeepsFirstPositionAfterRestore)
    {
        const std::array restore{Transfer{gpr, x2, x1}};
        const std::array rewrite{Transfer{gpr, x4, x2}, Transfer{gpr, x3, x1}};
        check(gpr, {swap_phase, restore, rewrite},
              {{gpr, x3, x1}, {gpr, x4, x2}});
    }

    TEST(JitTransferComposition, FixedOperandReadsSpill)
    {
        check(gpr, {spill, fixed_copy}, {{gpr, x2, slot}, {gpr, x2, x1}});
    }

    TEST(JitTransferComposition, SeparatesClassesAndUsesFrameOffsetIdentity)
    {
        const auto alias = PhysicalLocation::stack(
            {StackLocationKind::OutgoingCallArgument, -1});
        const std::array first{Transfer{simd, slot, v1},
                               Transfer{gpr, x1, local}};
        const std::array second{Transfer{gpr, alias, x2},
                                Transfer{simd, v1, slot}};
        check(gpr, {first, {}, second}, {{gpr, x1, local}, {gpr, x1, x2}});
        check(simd, {first, {}, second}, {{simd, slot, v1}});
        const std::array stack_copy{Transfer{simd, slot, local}};
        check(simd, {stack_copy}, {{simd, slot, local}});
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
            std::array<ParallelTransfer, 2> phases{spill, fixed_copy};

            TransferSequence entry(const Block *block) const
            {
                return block == source ? TransferSequence(phases).first(1)
                                       : TransferSequence{};
            }

            TransferSequence before(InstructionId id) const
            {
                return id == terminator ? TransferSequence(phases)
                                        : TransferSequence{};
            }

            TransferSequence exit(const Block *block) const
            {
                return block == source ? TransferSequence(phases).last(1)
                                       : TransferSequence{};
            }

            TransferSequence edge(const BlockEdge *arm) const
            {
                if(arm == taken)
                {
                    return TransferSequence(phases).first(1);
                }
                return arm == other ? TransferSequence(phases).last(1)
                                    : TransferSequence{};
            }
        };

        static_assert(TransferSchedule<FixtureSchedule>);
    }  // namespace

    TEST(JitTransferComposition,
         BorrowsPhasesByPointAndDistinguishesEqualTargets)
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
        EXPECT_EQ((std::vector<Transfer>{{gpr, x2, slot}, {gpr, x2, x1}}),
                  compose_transfers(gpr, schedule.before(branch.id())));
        EXPECT_TRUE(schedule.entry(target).empty());
        EXPECT_TRUE(schedule.exit(target).empty());
        EXPECT_TRUE(schedule.before(result.id()).empty());
    }
}  // namespace cl::jit
