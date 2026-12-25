#include "jit/materializer_composition.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

namespace cl::jit::materializer
{
    namespace
    {
        using enum AllocationType;
        const PhysicalLocation x1 =
            PhysicalLocation::reg({RegisterClass::GPR, 1});
        const PhysicalLocation x2 =
            PhysicalLocation::reg({RegisterClass::GPR, 2});
        const PhysicalLocation x3 =
            PhysicalLocation::reg({RegisterClass::GPR, 3});
        const PhysicalLocation x4 =
            PhysicalLocation::reg({RegisterClass::GPR, 4});
        const PhysicalLocation d0 =
            PhysicalLocation::reg({RegisterClass::SIMD, 0});
        const PhysicalLocation d3 =
            PhysicalLocation::reg({RegisterClass::SIMD, 3});
        const PhysicalLocation d4 =
            PhysicalLocation::reg({RegisterClass::SIMD, 4});
        const PhysicalLocation local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -56});
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -56});
        const PhysicalLocation slot =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -64});

        // Distinct initial values, one per physical cell. All stack accesses
        // in these fixtures are eight bytes, so frame offsets suffice here.
        auto effects(const TransferSequence &phases)
        {
            const std::array cells{x1, x2, x3, x4, d0, d3, d4, local, slot};
            auto values = cells;
            auto index = [&](PhysicalLocation location) {
                return std::ranges::find(cells, location) - cells.begin();
            };
            for(ParallelTransfer phase: phases)
            {
                const auto before = values;
                for(const Transfer &transfer: phase)
                {
                    values.at(index(transfer.destination)) =
                        before.at(index(transfer.source));
                }
            }
            return values;
        }

        void check(const TransferSequence &phases,
                   const std::vector<Transfer> &expected)
        {
            const std::vector<Transfer> result = compose_transfers(phases);
            ASSERT_EQ(expected.size(), result.size());
            for(size_t i = 0; i < result.size(); ++i)
            {
                SCOPED_TRACE(i);
                EXPECT_EQ(expected[i].type, result[i].type);
                EXPECT_TRUE(
                    expected[i].source.exactly_matches(result[i].source));
                EXPECT_TRUE(expected[i].destination.exactly_matches(
                    result[i].destination));
            }
            EXPECT_EQ(effects(phases), effects({result}));
        }

        const std::array swap_phase{Transfer{GPR64Raw, x2, x1},
                                    Transfer{GPR64Raw, x1, x2}};
    }  // namespace

    TEST(JitMaterializerComposition, RemovesIdentitiesAndCancellingSwaps)
    {
        const std::array identities{Transfer{GPR64Raw, x1, x1},
                                    Transfer{SIMD64, local, alias}};
        check({}, {});
        check({identities}, {});
        check({swap_phase, swap_phase}, {});
    }

    TEST(JitMaterializerComposition, PreservesTaggedReadAcrossUntaggedOverwrite)
    {
        const std::array read{Transfer{GPR64Tagged, local, x1},
                              Transfer{GPR64Raw, x2, alias}};
        const std::array forward{Transfer{GPR64Tagged, x1, x3}};
        check({read, forward}, {{GPR64Tagged, local, x1},
                                {GPR64Raw, x2, alias},
                                {GPR64Tagged, local, x3}});
    }

    TEST(JitMaterializerComposition, FansOutAfterSimultaneousSwap)
    {
        const std::array fan_out{Transfer{GPR64Raw, x2, x3},
                                 Transfer{GPR64Raw, x2, x1}};
        check({swap_phase, fan_out}, {{GPR64Raw, x1, x2}, {GPR64Raw, x1, x3}});
    }

    TEST(JitMaterializerComposition, KeepsFirstPositionAfterRestore)
    {
        const std::array restore{Transfer{GPR64Raw, x2, x1}};
        const std::array rewrite{Transfer{GPR64Raw, x4, x2},
                                 Transfer{GPR64Raw, x3, x1}};
        check({swap_phase, restore, rewrite},
              {{GPR64Raw, x3, x1}, {GPR64Raw, x4, x2}});
    }

    TEST(JitMaterializerComposition, FixedOperandReadsSpill)
    {
        const std::array spill{Transfer{GPR64Raw, x2, slot}};
        const std::array fixed{Transfer{GPR64Raw, slot, x1}};
        check({spill, fixed}, {{GPR64Raw, x2, slot}, {GPR64Raw, x2, x1}});
    }

    TEST(JitMaterializerComposition, KeepsLastTypeAndAliasAtFirstPosition)
    {
        const std::array stores{Transfer{GPR64Raw, x1, local},
                                Transfer{GPR64Raw, x2, slot}};
        const std::array replace{Transfer{SIMD64, d3, alias}};
        check({stores, replace}, {{SIMD64, d3, alias}, {GPR64Raw, x2, slot}});
    }

    TEST(JitMaterializerComposition, ReadsOldSlotBeforeEachTypeChange)
    {
        const std::array first{Transfer{SIMD64, local, d0},
                               Transfer{GPR64Raw, x1, alias}};
        const std::array second{Transfer{GPR64Raw, local, x2},
                                Transfer{SIMD64, d3, local}};
        const std::array last{Transfer{SIMD64, alias, d4}};
        check({first, second, last}, {{SIMD64, local, d0},
                                      {SIMD64, d3, local},
                                      {GPR64Raw, x1, x2},
                                      {SIMD64, d3, d4}});
    }

    TEST(JitMaterializerComposition, PreservesSourceAcrossAliasedRead)
    {
        const std::array first{Transfer{GPR64Raw, slot, local}};
        const std::array second{Transfer{GPR64Raw, alias, x3},
                                Transfer{GPR64Raw, x1, alias}};
        check({first, second}, {{GPR64Raw, x1, alias}, {GPR64Raw, slot, x3}});
    }

    TEST(JitMaterializerComposition, LastWriterDeterminesRegisterWidth)
    {
        const std::array narrow{Transfer{GPR32Raw, x2, x1},
                                Transfer{SIMD64, d3, d0}};
        const std::array wide{Transfer{SIMD128, d4, d0},
                              Transfer{GPR64Raw, x3, x1}};
        check({narrow, wide}, {{GPR64Raw, x3, x1}, {SIMD128, d4, d0}});
    }
}  // namespace cl::jit::materializer
