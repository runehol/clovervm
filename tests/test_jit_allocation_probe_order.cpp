#include "jit/allocation/probe_order.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace cl::jit::allocation
{
    namespace
    {
        constexpr PhysicalRegister x(uint8_t n)
        {
            return {RegisterClass::GPR, n};
        }

        constexpr ScratchPair scratch{x(16), x(17)};

        RegisterClassDefinition
        pool(std::span<const PhysicalRegister> order,
             std::span<const PhysicalRegister> preserved = {})
        {
            RegisterSet requires_preservation;
            for(PhysicalRegister reg: preserved)
                requires_preservation.insert(reg);
            return {RegisterClass::GPR, order, scratch, requires_preservation};
        }

        void occupy(OccupancyTable &occupancy, PhysicalRegister reg)
        {
            occupancy.get_or_create(PhysicalLocation::reg(reg))
                .push_back({{10, 12}, SliceId(0)});
        }
    }  // namespace

    TEST(JitRegisterProbeOrder, RotatesEachGroupAcrossItsOwnPeriod)
    {
        constexpr std::array regs{x(3), x(20), x(1), x(19), x(2)};
        const auto definition = pool(regs, std::array{x(19), x(20)});
        constexpr std::array ordinary{x(3), x(1), x(2)};
        constexpr std::array preserved{x(20), x(19)};
        RegisterProbeOrder order;
        for(uint64_t counter = 0; counter < 6; ++counter)
        {
            build_register_probe_order(definition, {}, {}, counter, order);
            ASSERT_EQ(regs.size(), order.size());
            for(size_t i = 0; i < ordinary.size(); ++i)
                EXPECT_EQ(ordinary[(counter + i) % ordinary.size()], order[i]);
            for(size_t i = 0; i < preserved.size(); ++i)
                EXPECT_EQ(preserved[(counter + i) % preserved.size()],
                          order[ordinary.size() + i]);
        }
    }

    TEST(JitRegisterProbeOrder, OccupiedPreservedRegistersJoinOrdinaryGroup)
    {
        const auto definition =
            pool(std::array{x(19), x(20), x(0)}, std::array{x(19), x(20)});
        OccupancyTable occupancy;
        RegisterProbeOrder order;
        build_register_probe_order(definition, occupancy, {}, 0, order);
        EXPECT_EQ((RegisterProbeOrder{x(0), x(19), x(20)}), order);
        occupy(occupancy, x(20));
        build_register_probe_order(definition, occupancy, {}, 0, order);
        EXPECT_EQ((RegisterProbeOrder{x(20), x(0), x(19)}), order);
    }

    TEST(JitRegisterProbeOrder, RotatesEqualBenefitsInBackendOrder)
    {
        const auto definition =
            pool(std::array{x(4), x(1), x(20), x(3), x(0), x(19), x(2)},
                 std::array{x(19), x(20)});
        OccupancyTable occupancy;
        for(PhysicalRegister reg: {x(1), x(3), x(4), x(20)})
            occupy(occupancy, reg);
        const PlacementPreferences prefs{
            {PhysicalLocation::reg(x(1)), 10},
            {PhysicalLocation::reg(x(3)), 10},
            {PhysicalLocation::reg(x(4)), 10},
            {PhysicalLocation::reg(x(20)), 100},
            {PhysicalLocation::reg(x(16)), 200},
            {PhysicalLocation::reg({RegisterClass::SIMD, 1}), 200},
            {PhysicalLocation::stack({StackLocationKind::SpillSlot, -8}), 200}};
        RegisterProbeOrder order;
        build_register_probe_order(definition, occupancy, prefs, 1, order);
        EXPECT_EQ(
            (RegisterProbeOrder{x(20), x(1), x(3), x(4), x(2), x(0), x(19)}),
            order);
        // UINT64_MAX is a multiple of three but odd.
        build_register_probe_order(definition, occupancy, prefs,
                                   std::numeric_limits<uint64_t>::max(), order);
        EXPECT_EQ(
            (RegisterProbeOrder{x(20), x(4), x(1), x(3), x(2), x(0), x(19)}),
            order);
    }

    TEST(JitRegisterProbeOrder, CoversFullPoolSingletonAndEmptyPool)
    {
        RegisterProbeOrder all;
        for(uint8_t i = 0; i < PhysicalRegister::MaxRegistersPerClass; ++i)
            if(i != 16 && i != 17)
                all.push_back(x(i));
        RegisterProbeOrder order;
        build_register_probe_order(pool(all), {}, {}, all.size(), order);
        EXPECT_EQ(all, order);
        build_register_probe_order(pool(std::array{x(63)}), {}, {}, 42, order);
        EXPECT_EQ((RegisterProbeOrder{x(63)}), order);
        build_register_probe_order(pool({}), {}, {}, 42, order);
        EXPECT_TRUE(order.empty());
    }

    TEST(JitRegisterProbeOrder, RejectsPreservationOutsidePool)
    {
        EXPECT_DEATH((void)pool(std::array{x(0)}, std::array{x(19)}),
                     "non-allocatable register");
    }
}  // namespace cl::jit::allocation
