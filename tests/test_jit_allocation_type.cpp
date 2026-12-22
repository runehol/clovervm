#include "jit/transfer_storage.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <variant>

namespace cl::jit
{
    namespace
    {
        using enum AllocationType;

        constexpr PhysicalRegister x0(RegisterClass::GPR, 0);
        constexpr PhysicalRegister x1(RegisterClass::GPR, 1);
        constexpr PhysicalRegister d0(RegisterClass::SIMD, 0);
        constexpr MaterializationScratch scratch{
            {{RegisterClass::GPR, 16}, {RegisterClass::GPR, 17}},
            {{RegisterClass::SIMD, 30}, {RegisterClass::SIMD, 31}}};

        PhysicalLocation spill(int32_t offset)
        {
            return PhysicalLocation::stack(
                {StackLocationKind::SpillSlot, offset});
        }
    }  // namespace

    TEST(JitAllocationType, RegisterStorageIgnoresWidth)
    {
        const Storage w = storage(GPR32, PhysicalLocation::reg(x0));
        const Storage x = storage(GPR64, PhysicalLocation::reg(x0));
        const Storage d = storage(SIMD64, PhysicalLocation::reg(d0));
        const Storage q = storage(SIMD128, PhysicalLocation::reg(d0));
        EXPECT_EQ(w, x);
        EXPECT_EQ(d, q);
        EXPECT_TRUE(interferes(w, x));
        EXPECT_TRUE(interferes(d, q));
        EXPECT_FALSE(interferes(x, d));
        EXPECT_FALSE(interferes(x, storage(GPR64, PhysicalLocation::reg(x1))));
        EXPECT_FALSE(interferes(x, storage(GPR64, spill(0))));
        EXPECT_DEATH((void)storage(GPR64, PhysicalLocation::reg(d0)),
                     "register class does not match");
    }

    TEST(JitAllocationType, StackIdentityUsesExtentAndPreservesAccessMetadata)
    {
        const PhysicalLocation local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -7});
        const PhysicalLocation slot = spill(-7);
        const Storage x = storage(GPR64, slot);
        const Storage d = storage(SIMD64, local);
        EXPECT_EQ(x, d);
        EXPECT_TRUE(interferes(x, d));
        EXPECT_EQ((StackExtent{-56, 8}), std::get<StackExtent>(d));
        EXPECT_FALSE(local.exactly_matches(slot));
        EXPECT_EQ(StackLocationKind::LocalOrTemporary, local.stack().kind());
        EXPECT_EQ(StackLocationKind::SpillSlot, slot.stack().kind());
    }

    TEST(JitAllocationType, OverlapIsDistinctFromEqualityAndAdjacency)
    {
        const Storage w = storage(GPR32, spill(-1));
        const Storage x = storage(GPR64, spill(-1));
        const Storage q = storage(SIMD128, spill(-1));
        const Storage next = storage(SIMD64, spill(0));
        EXPECT_EQ((StackExtent{-8, 4}), std::get<StackExtent>(w));
        EXPECT_EQ((StackExtent{-8, 16}), std::get<StackExtent>(q));
        EXPECT_NE(w, x);
        EXPECT_TRUE(interferes(w, x));
        EXPECT_TRUE(interferes(x, w));
        EXPECT_FALSE(interferes(x, next));
        EXPECT_NE(q, next);
        EXPECT_TRUE(interferes(q, next));
        EXPECT_TRUE(interferes(next, q));
        EXPECT_FALSE(interferes(q, storage(GPR32, spill(1))));
    }

    TEST(JitAllocationType, FrameOffsetScalingWidensBeforeMultiplication)
    {
        EXPECT_EQ((StackExtent{int64_t{INT32_MIN} * 8, 8}),
                  std::get<StackExtent>(storage(GPR64, spill(INT32_MIN))));
        EXPECT_EQ((StackExtent{int64_t{INT32_MAX} * 8, 16}),
                  std::get<StackExtent>(storage(SIMD128, spill(INT32_MAX))));
    }

    TEST(JitAllocationType, ScratchRolesAreReservedAcrossWidths)
    {
        for(AllocationType type: {GPR32, GPR64, SIMD64, SIMD128})
        {
            const ScratchPair pair = scratch_for(scratch, type);
            const ScratchPair expected =
                type == GPR32 || type == GPR64 ? scratch.gpr : scratch.simd;
            EXPECT_EQ(expected.saved, pair.saved);
            EXPECT_EQ(expected.temporary, pair.temporary);
            for(AllocationType other: {GPR32, GPR64, SIMD64, SIMD128})
            {
                EXPECT_FALSE(interferes(
                    storage(type, PhysicalLocation::reg(pair.saved)),
                    storage(other,
                            PhysicalLocation::reg(
                                scratch_for(scratch, other).temporary))));
            }
        }
    }

    TEST(JitAllocationType, InvalidScratchRejectedWithoutTransferOperands)
    {
        const PhysicalRegister saved = scratch_for(scratch, GPR32).saved;
        const ScratchPair aliased{saved, scratch_for(scratch, GPR64).saved};
        EXPECT_DEATH(
            (void)RegisterClassDefinition(RegisterClass::GPR, {}, aliased),
            "scratch registers must be distinct");
        const std::array order{x0, x1, saved};
        EXPECT_DEATH((void)RegisterClassDefinition(RegisterClass::GPR, order,
                                                   scratch_for(scratch, GPR64)),
                     "scratch register is also allocatable");
    }
}  // namespace cl::jit
