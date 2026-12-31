#include "jit/materializer_resolver.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <type_traits>
#include <variant>

namespace cl::jit::materializer
{
    namespace
    {
        using enum AllocationType;
        constexpr PhysicalRegister x0(RegisterClass::GPR, 0);
        constexpr PhysicalRegister x1(RegisterClass::GPR, 1);
        constexpr PhysicalRegister x2(RegisterClass::GPR, 2);
        constexpr PhysicalRegister x3(RegisterClass::GPR, 3);
        constexpr PhysicalRegister d0(RegisterClass::SIMD, 0);
        constexpr PhysicalRegister d1(RegisterClass::SIMD, 1);
        constexpr StackLocation a(StackLocationKind::SpillSlot, -8);
        constexpr StackLocation b(StackLocationKind::SpillSlot, -16);
        constexpr StackLocation c(StackLocationKind::SpillSlot, -24);
        constexpr ScratchRegister saved = ScratchRegister::Saved;
        constexpr ScratchRegister temp = ScratchRegister::Temporary;

        PhysicalLocation location(PhysicalRegister reg)
        {
            return PhysicalLocation::reg(reg);
        }

        PhysicalLocation location(StackLocation slot)
        {
            return PhysicalLocation::stack(slot);
        }

        Transfer write(AllocationType type, auto destination, auto source)
        {
            return {type, location(source), location(destination)};
        }

        void check_operand(const AnyRegister &expected,
                           const AnyRegister &actual)
        {
            EXPECT_EQ(expected, actual);
        }

        void check_operand(StackLocation expected, StackLocation actual)
        {
            EXPECT_EQ(expected.kind(), actual.kind());
            EXPECT_EQ(expected.byte_offset(), actual.byte_offset());
        }

        void check(const TransferSequence &phases, const Copies &expected)
        {
            const Copies actual = lower_transfers(phases);
            ASSERT_EQ(expected.size(), actual.size());
            for(size_t i = 0; i < actual.size(); ++i)
            {
                SCOPED_TRACE(i);
                EXPECT_EQ(expected[i].type, actual[i].type);
                ASSERT_EQ(expected[i].operation.index(),
                          actual[i].operation.index());
                std::visit(
                    [&](const auto &op) {
                        const auto &wanted =
                            std::get<std::decay_t<decltype(op)>>(
                                expected[i].operation);
                        check_operand(wanted.destination, op.destination);
                        check_operand(wanted.source, op.source);
                    },
                    actual[i].operation);
            }
        }
    }  // namespace

    TEST(JitMaterializerResolver, SameOffsetAcrossAreasNeedsAnActualCopy)
    {
        constexpr StackLocation incoming(StackLocationKind::IncomingParameter,
                                         32);
        constexpr StackLocation outgoing(
            StackLocationKind::OutgoingCallArgument, 32);
        constexpr StackLocation spill(StackLocationKind::SpillSlot, -8);
        const ParallelTransfer phase{write(GPR64Tagged, outgoing, incoming),
                                     write(GPR64Tagged, spill, spill)};
        check({phase}, {{GPR64Tagged, LoadStack{temp, incoming}},
                        {GPR64Tagged, StoreStack{outgoing, temp}}});
        const ParallelTransfer identity{write(GPR64Tagged, incoming, incoming)};
        check({identity}, {});
    }

    TEST(JitMaterializerResolver, EmptyAndCancellingSchedules)
    {
        const ParallelTransfer swap{write(GPR64Raw, x1, x2),
                                    write(GPR64Raw, x2, x1)};
        check({}, {});
        check({swap, swap}, {});
    }

    TEST(JitMaterializerResolver, ReadingSlotPrecedesOverwriteAcrossClasses)
    {
        const ParallelTransfer phase{write(GPR64Raw, a, x1),
                                     write(SIMD64, d0, a), write(SIMD64, b, d1),
                                     write(GPR64Raw, x2, b)};
        check({phase}, {{SIMD64, LoadStack{d0, a}},
                        {GPR64Raw, LoadStack{x2, b}},
                        {GPR64Raw, StoreStack{a, x1}},
                        {SIMD64, StoreStack{b, d1}}});
    }

    TEST(JitMaterializerResolver, CycleSaveUsesReaderTypeAndStackKind)
    {
        const ParallelTransfer phase{write(GPR64Raw, a, b),
                                     write(SIMD64, b, a)};
        check({phase}, {{SIMD64, LoadStack{saved, a}},
                        {GPR64Raw, LoadStack{temp, b}},
                        {GPR64Raw, StoreStack{a, temp}},
                        {SIMD64, StoreStack{b, saved}}});
    }

    TEST(JitMaterializerResolver, WidthChangesAndInterleavedCycles)
    {
        const ParallelTransfer phase{
            write(GPR64Raw, x1, x2), write(GPR32Raw, x0, x3),
            write(GPR32Raw, x2, x1), write(GPR64Raw, x3, x0)};
        check({phase}, {{GPR32Raw, Mov{saved, x1}},
                        {GPR64Raw, Mov{x1, x2}},
                        {GPR32Raw, Mov{x2, saved}},
                        {GPR64Raw, Mov{saved, x0}},
                        {GPR32Raw, Mov{x0, x3}},
                        {GPR64Raw, Mov{x3, saved}}});
    }

    TEST(JitMaterializerResolver, InterleavedCyclesUseTheirOwnScratchClass)
    {
        const ParallelTransfer phase{
            write(SIMD64, d0, d1), write(GPR64Raw, x1, x2),
            write(GPR64Raw, x2, x1), write(SIMD64, d1, d0)};
        check({phase}, {{SIMD64, Mov{saved, d0}},
                        {SIMD64, Mov{d0, d1}},
                        {SIMD64, Mov{d1, saved}},
                        {GPR64Raw, Mov{saved, x1}},
                        {GPR64Raw, Mov{x1, x2}},
                        {GPR64Raw, Mov{x2, saved}}});
    }

    TEST(JitMaterializerResolver, StackSwapKeepsSavedLiveAcrossTemporary)
    {
        const ParallelTransfer phase{write(GPR64Raw, a, b),
                                     write(GPR64Raw, b, a)};
        check({phase}, {{GPR64Raw, LoadStack{saved, a}},
                        {GPR64Raw, LoadStack{temp, b}},
                        {GPR64Raw, StoreStack{a, temp}},
                        {GPR64Raw, StoreStack{b, saved}}});
    }

    TEST(JitMaterializerResolver, ReadyRegisterTiesAndLastReader)
    {
        const ParallelTransfer phase{
            write(GPR64Raw, x0, x1), write(GPR64Raw, x1, x2),
            write(SIMD128, d0, d1), write(GPR64Raw, x3, x1)};
        check({phase}, {{GPR64Raw, Mov{x0, x1}},
                        {SIMD128, Mov{d0, d1}},
                        {GPR64Raw, Mov{x3, x1}},
                        {GPR64Raw, Mov{x1, x2}}});
    }

    TEST(JitMaterializerResolver, StoreReleasesLoadBeforeStackCopy)
    {
        const ParallelTransfer phase{write(GPR64Raw, b, a),
                                     write(GPR64Raw, c, x0),
                                     write(GPR64Raw, x0, a)};
        check({phase}, {{GPR64Raw, StoreStack{c, x0}},
                        {GPR64Raw, LoadStack{x0, a}},
                        {GPR64Raw, StoreStack{b, x0}}});
    }

    TEST(JitMaterializerResolver, ComposedLoadFeedsRegisterAndStack)
    {
        const ParallelTransfer first{write(SIMD64, d0, a)};
        const ParallelTransfer second{write(SIMD64, d1, d0),
                                      write(SIMD64, b, d0)};
        check({first, second}, {{SIMD64, LoadStack{d0, a}},
                                {SIMD64, Mov{d1, d0}},
                                {SIMD64, StoreStack{b, d0}}});
    }

    TEST(JitMaterializerResolver, LoadReuseImmediatelyReleasesAliasedWriter)
    {
        const ParallelTransfer phase{write(SIMD64, a, d0),
                                     write(GPR64Raw, x0, a),
                                     write(GPR64Raw, b, a)};
        check({phase}, {{GPR64Raw, LoadStack{x0, a}},
                        {SIMD64, StoreStack{a, d0}},
                        {GPR64Raw, StoreStack{b, x0}}});
    }

    TEST(JitMaterializerResolver, ReadyStackCopyBeforeBlockedCycle)
    {
        const ParallelTransfer phase{write(GPR64Raw, x0, a),
                                     write(GPR64Raw, a, x0),
                                     write(GPR64Raw, b, a)};
        check({phase}, {{GPR64Raw, LoadStack{temp, a}},
                        {GPR64Raw, StoreStack{b, temp}},
                        {GPR64Raw, Mov{saved, x0}},
                        {GPR64Raw, LoadStack{x0, a}},
                        {GPR64Raw, StoreStack{a, saved}}});
    }
}  // namespace cl::jit::materializer
