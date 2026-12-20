#include "jit/transfer_resolver.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <type_traits>
#include <vector>

namespace cl::jit
{
    namespace
    {
        constexpr auto saved = ScratchRegister::Saved;
        constexpr auto temporary = ScratchRegister::Temporary;

        PhysicalRegister x(uint8_t index)
        {
            return {RegisterClass::GPR, index};
        }
        PhysicalRegister v(uint8_t index)
        {
            return {RegisterClass::SIMD, index};
        }
        StackLocation slot(int32_t index)
        {
            return {StackLocationKind::SpillSlot, -index - 1};
        }

        PhysicalLocation location(PhysicalRegister reg)
        {
            return PhysicalLocation::reg(reg);
        }
        PhysicalLocation location(StackLocation cell)
        {
            return PhysicalLocation::stack(cell);
        }

        // Spell the fixtures in Lean's destination-first order.
        Transfer write(auto destination, auto source,
                       RegisterClass cls = RegisterClass::GPR)
        {
            return {cls, location(source), location(destination)};
        }

        // Each fixture cell initially contains its own index. Scratch cells
        // start with distinct values that must never reach a final result.
        // GPRs 0..4, SIMD registers 5..9, stack 10..12, scratch 13..16.
        size_t cell(PhysicalRegister reg)
        {
            EXPECT_LT(reg.number(), 5);
            return (reg.register_class() == RegisterClass::GPR ? 0u : 5u) +
                   reg.number();
        }

        size_t cell(StackLocation stack)
        {
            EXPECT_EQ(StackLocationKind::SpillSlot, stack.kind());
            EXPECT_GE(stack.frame_offset(), -3);
            EXPECT_LT(stack.frame_offset(), 0);
            return 10 + static_cast<size_t>(-stack.frame_offset() - 1);
        }

        size_t cell(PhysicalLocation loc)
        {
            return loc.is_register() ? cell(loc.reg()) : cell(loc.stack());
        }

        size_t cell(const AnyRegister &reg, RegisterClass cls)
        {
            if(auto *r = std::get_if<PhysicalRegister>(&reg))
            {
                EXPECT_EQ(cls, r->register_class());
                return cell(*r);
            }
            return (cls == RegisterClass::GPR ? 13u : 15u) +
                   (std::get<ScratchRegister>(reg) == saved ? 0u : 1u);
        }

        size_t cell(StackLocation stack, RegisterClass) { return cell(stack); }

        using State = std::array<size_t, 17>;

        void execute(State &state, RegisterClass cls,
                     const std::vector<InsertedCopy> &copies,
                     const std::vector<InsertedCopy> &expected)
        {
            ASSERT_EQ(expected.size(), copies.size());
            for(size_t i = 0; i < copies.size(); ++i)
            {
                SCOPED_TRACE(i);
                ASSERT_EQ(expected[i].index(), copies[i].index());
                std::visit(
                    [&](const auto &copy) {
                        const auto &wanted =
                            std::get<std::decay_t<decltype(copy)>>(expected[i]);
                        EXPECT_EQ(cell(wanted.destination, cls),
                                  cell(copy.destination, cls));
                        EXPECT_EQ(cell(wanted.source, cls),
                                  cell(copy.source, cls));
                        state.at(cell(copy.destination, cls)) =
                            state.at(cell(copy.source, cls));
                    },
                    copies[i]);
            }
        }

        void check(std::initializer_list<ParallelTransfer> phases,
                   const std::vector<InsertedCopy> &gpr,
                   const std::vector<InsertedCopy> &simd = {})
        {
            State sequential{};
            for(size_t i = 0; i < sequential.size(); ++i)
            {
                sequential[i] = i;
            }
            State parallel = sequential;
            for(ParallelTransfer phase: phases)
            {
                const State before = parallel;
                for(const auto &transfer: phase)
                {
                    parallel.at(cell(transfer.destination)) =
                        before.at(cell(transfer.source));
                }
            }
            auto copies = lower_transfers(phases);
            EXPECT_EQ(gpr.empty() && simd.empty(), copies.empty());
            execute(sequential, RegisterClass::GPR, copies.gpr, gpr);
            execute(sequential, RegisterClass::SIMD, copies.simd, simd);
            for(size_t i = 0; i < 13; ++i)
            {
                EXPECT_EQ(parallel[i], sequential[i]) << "cell " << i;
            }
        }

        const std::array swap_phase{write(x(1), x(2)), write(x(2), x(1))};
    }  // namespace

    TEST(JitTransferResolver, EmptyAndCancelled)
    {
        check({}, {});
        check({swap_phase, swap_phase}, {});
    }

    TEST(JitTransferResolver, RestoredDestinationRetainsPriority)
    {
        const std::array restore{write(x(1), x(2))};
        const std::array rewrite{write(x(2), x(4)), write(x(1), x(3))};
        check({swap_phase, restore, rewrite},
              {Mov{x(1), x(3)}, Mov{x(2), x(4)}});
    }

    TEST(JitTransferResolver, LastReaderReleasesWriter)
    {
        const std::array phase{write(x(1), x(2)), write(x(2), x(3)),
                               write(x(4), x(2))};
        check({phase}, {Mov{x(1), x(2)}, Mov{x(4), x(2)}, Mov{x(2), x(3)}});
    }

    TEST(JitTransferResolver, StoreReleasesLoadBeforeStackCopy)
    {
        const std::array phase{write(slot(1), slot(0)), write(slot(2), x(0)),
                               write(x(0), slot(0))};
        check({phase}, {StoreStack{slot(2), x(0)}, LoadStack{x(0), slot(0)},
                        StoreStack{slot(1), x(0)}});
    }

    TEST(JitTransferResolver, LoadFeedsRegisterAndStackReaders)
    {
        const std::array phase{write(slot(1), slot(0)), write(x(0), slot(0)),
                               write(x(1), slot(0))};
        check({phase}, {LoadStack{x(0), slot(0)}, Mov{x(1), x(0)},
                        StoreStack{slot(1), x(0)}});
    }

    TEST(JitTransferResolver, LoadRedirectReleasesStackWriterImmediately)
    {
        const std::array phase{write(slot(0), x(2)), write(x(0), slot(0)),
                               write(slot(1), slot(0))};
        check({phase}, {LoadStack{x(0), slot(0)}, StoreStack{slot(0), x(2)},
                        StoreStack{slot(1), x(0)}});
    }

    TEST(JitTransferResolver, FinishesCycleBeforeReusingSaved)
    {
        check({swap_phase},
              {Mov{saved, x(1)}, Mov{x(1), x(2)}, Mov{x(2), saved}});
        const std::array phase{write(x(1), x(2)), write(x(3), x(4)),
                               write(x(2), x(1)), write(x(4), x(3))};
        check({phase}, {Mov{saved, x(1)}, Mov{x(1), x(2)}, Mov{x(2), saved},
                        Mov{saved, x(3)}, Mov{x(3), x(4)}, Mov{x(4), saved}});
    }

    TEST(JitTransferResolver, CycleBreakingLoadPreservesOldRegister)
    {
        const std::array phase{write(x(0), slot(0)), write(slot(0), x(0))};
        check({phase}, {Mov{saved, x(0)}, LoadStack{x(0), slot(0)},
                        StoreStack{slot(0), saved}});
    }

    TEST(JitTransferResolver, StackSwapKeepsSavedLiveAcrossTemporary)
    {
        const std::array phase{write(slot(0), slot(1)),
                               write(slot(1), slot(0))};
        check({phase},
              {LoadStack{saved, slot(0)}, LoadStack{temporary, slot(1)},
               StoreStack{slot(0), temporary}, StoreStack{slot(1), saved}});
    }

    TEST(JitTransferResolver, ReadyStackCopyPrecedesCycle)
    {
        const std::array phase{write(x(0), slot(0)), write(slot(0), x(0)),
                               write(slot(1), slot(0))};
        check({phase}, {LoadStack{temporary, slot(0)},
                        StoreStack{slot(1), temporary}, Mov{saved, x(0)},
                        LoadStack{x(0), slot(0)}, StoreStack{slot(0), saved}});
    }

    TEST(JitTransferResolver, ComposedSIMDLoadFeedsBothReaders)
    {
        constexpr auto simd = RegisterClass::SIMD;
        const std::array first{write(v(1), slot(0), simd)};
        const std::array second{write(v(2), v(1), simd),
                                write(slot(1), v(1), simd)};
        check({first, second}, {},
              {LoadStack{v(1), slot(0)}, Mov{v(2), v(1)},
               StoreStack{slot(1), v(1)}});
    }

    TEST(JitTransferResolver, SeparateScratchRolesForBothClasses)
    {
        constexpr auto simd = RegisterClass::SIMD;
        const std::array phase{write(v(1), v(2), simd), write(x(1), x(2)),
                               write(x(2), x(1)), write(v(2), v(1), simd)};
        check({phase}, {Mov{saved, x(1)}, Mov{x(1), x(2)}, Mov{x(2), saved}},
              {Mov{saved, v(1)}, Mov{v(1), v(2)}, Mov{v(2), saved}});
    }
}  // namespace cl::jit
