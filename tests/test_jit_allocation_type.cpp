#include "jit/transfer_storage.h"

#include "jit/allocation_publication.h"
#include "jit/allocation_target.h"

#include <gtest/gtest.h>

#include <algorithm>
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

    TEST(JitAllocationTarget, FixedRegistersMayBeOutsideThePoolButNeverScratch)
    {
        constexpr std::array gprs{x1, x0};
        constexpr std::array simds{d0};
        const AllocationTarget target(
            {RegisterClass::GPR, gprs, scratch.gpr},
            {RegisterClass::SIMD, simds, scratch.simd});
        for(AllocationType type:
            {GPR32Raw, GPR64Raw, GPR64Tagged, SIMD64, SIMD128})
        {
            const RegisterClass cls = register_class(type);
            const RegisterClassDefinition &pool = target.register_class(cls);
            const PhysicalRegister fixed(cls, 2);
            EXPECT_FALSE(pool.members().contains(fixed));
            EXPECT_TRUE(target.valid_fixed(type, PhysicalLocation::reg(fixed)));
            EXPECT_TRUE(target.valid_fixed(type, spill(-8)));
            EXPECT_FALSE(target.valid_fixed(
                type,
                PhysicalLocation::reg(cls == RegisterClass::GPR ? d0 : x0)));
            EXPECT_FALSE(target.valid_fixed(
                type, PhysicalLocation::reg(pool.scratch().saved)));
            EXPECT_FALSE(target.valid_fixed(
                type, PhysicalLocation::reg(pool.scratch().temporary)));
            if(cls == RegisterClass::GPR)
                EXPECT_TRUE(std::ranges::equal(pool.allocation_order(), gprs));
            else
                EXPECT_TRUE(std::ranges::equal(pool.allocation_order(), simds));
        }
    }

    TEST(JitAllocationTarget, RejectsSwappedRegisterClasses)
    {
        const RegisterClassDefinition gpr(RegisterClass::GPR, {}, scratch.gpr);
        const RegisterClassDefinition simd(RegisterClass::SIMD, {},
                                           scratch.simd);
        EXPECT_DEATH((void)AllocationTarget(simd, gpr),
                     "target register classes");
    }

    TEST(JitAllocationType, TaggedValuesShareStorageButPreserveTransferType)
    {
        EXPECT_EQ(RegisterClass::GPR, register_class(GPR64Tagged));
        EXPECT_EQ(8, byte_width(GPR64Tagged));
        const PhysicalLocation reg = PhysicalLocation::reg(x0);
        const PhysicalLocation cell = spill(-8);
        EXPECT_EQ(storage(GPR64Raw, reg), storage(GPR64Tagged, reg));
        EXPECT_EQ(storage(GPR64Raw, cell), storage(GPR64Tagged, cell));
        const std::array store{Transfer{GPR64Tagged, reg, cell}};
        const std::array load{Transfer{GPR64Tagged, cell, reg}};
        const std::array wrong{Transfer{GPR64Raw, cell, reg}};
        verify_transfer_sequence({store}, {load});
        EXPECT_DEATH(verify_transfer_sequence({store}, {wrong}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitAllocationType, RegisterStorageIgnoresWidth)
    {
        const Storage w = storage(GPR32Raw, PhysicalLocation::reg(x0));
        const Storage x = storage(GPR64Raw, PhysicalLocation::reg(x0));
        const Storage d = storage(SIMD64, PhysicalLocation::reg(d0));
        const Storage q = storage(SIMD128, PhysicalLocation::reg(d0));
        EXPECT_EQ(w, x);
        EXPECT_EQ(d, q);
        EXPECT_TRUE(interferes(w, x));
        EXPECT_TRUE(interferes(d, q));
        EXPECT_FALSE(interferes(x, d));
        EXPECT_FALSE(
            interferes(x, storage(GPR64Raw, PhysicalLocation::reg(x1))));
        EXPECT_FALSE(interferes(x, storage(GPR64Raw, spill(0))));
        EXPECT_DEATH((void)storage(GPR64Raw, PhysicalLocation::reg(d0)),
                     "register class does not match");
    }

    TEST(JitAllocationType, StackIdentityUsesExtentAndPreservesAccessMetadata)
    {
        const PhysicalLocation local =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -56});
        const PhysicalLocation slot = spill(-56);
        const Storage x = storage(GPR64Raw, slot);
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
        const Storage w = storage(GPR32Raw, spill(-8));
        const Storage x = storage(GPR64Raw, spill(-8));
        const Storage q = storage(SIMD128, spill(-8));
        const Storage next = storage(SIMD64, spill(0));
        EXPECT_EQ((StackExtent{-8, 4}), std::get<StackExtent>(w));
        EXPECT_EQ((StackExtent{-8, 16}), std::get<StackExtent>(q));
        EXPECT_NE(w, x);
        EXPECT_TRUE(interferes(w, x));
        EXPECT_TRUE(interferes(x, w));
        EXPECT_FALSE(interferes(x, next));
        const Storage upper = storage(GPR32Raw, spill(-4));
        EXPECT_FALSE(interferes(w, upper));
        EXPECT_TRUE(interferes(x, upper));
        EXPECT_NE(q, next);
        EXPECT_TRUE(interferes(q, next));
        EXPECT_TRUE(interferes(next, q));
        EXPECT_FALSE(interferes(q, storage(GPR32Raw, spill(8))));
    }

    TEST(JitTransferSequence, MixedCycleReadsBeforeRetypingAliasedSlots)
    {
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        const std::array swap{Transfer{GPR64Raw, spill(-8), spill(-16)},
                              Transfer{SIMD64, spill(-16), alias}};
        const std::array undo{Transfer{SIMD64, spill(-8), spill(-16)},
                              Transfer{GPR64Raw, spill(-16), alias}};
        verify_transfer_sequence({swap}, {undo});
        verify_transfer_sequence({}, {swap, undo});
        EXPECT_DEATH(verify_transfer_sequence({swap}, {swap}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitTransferSequence, ConflictingFirstReadsIncludeIdentities)
    {
        const std::array reads{
            Transfer{GPR64Raw, spill(0), spill(0)},
            Transfer{SIMD64, spill(0), PhysicalLocation::reg(d0)}};
        EXPECT_DEATH(verify_transfer_sequence({}, {reads}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitTransferSequence, RegisterWidthChangesOnlyOnWrite)
    {
        const PhysicalLocation a = PhysicalLocation::reg(x0);
        const PhysicalLocation b = PhysicalLocation::reg(x1);
        const std::array narrow{Transfer{GPR32Raw, spill(0), a}};
        const std::array widen{Transfer{GPR64Raw, spill(8), a}};
        const std::array read{Transfer{GPR64Raw, a, b}};
        const std::array discard{Transfer{GPR64Raw, spill(16), b}};
        verify_transfer_sequence({narrow}, {widen, read});
        EXPECT_DEATH(verify_transfer_sequence({narrow}, {read, discard}),
                     "inconsistent JIT transfer read type");
    }

    TEST(JitTransferSequence, DuplicateDestinationsUseStorageIdentity)
    {
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
        const std::array writes{
            Transfer{GPR64Raw, PhysicalLocation::reg(x0), spill(-8)},
            Transfer{SIMD64, PhysicalLocation::reg(d0), alias}};
        EXPECT_DEATH(verify_transfer_sequence({writes}, {}),
                     "duplicate JIT transfer destination");
        const PhysicalLocation reg = PhysicalLocation::reg(x0);
        const std::array widths{Transfer{GPR32Raw, spill(0), reg},
                                Transfer{GPR64Raw, spill(8), reg}};
        EXPECT_DEATH(verify_transfer_sequence({}, {widths}),
                     "duplicate JIT transfer destination");
    }

    TEST(JitTransferSequence, OverlapIncludesCancelledAndDiscardedAccesses)
    {
        const std::array swap{Transfer{SIMD128, spill(0), spill(16)},
                              Transfer{SIMD128, spill(16), spill(0)}};
        const std::array adjacent{
            Transfer{GPR64Raw, spill(32), PhysicalLocation::reg(x0)}};
        verify_transfer_sequence({swap, swap}, {adjacent});
        const std::array partial{
            Transfer{SIMD128, PhysicalLocation::reg(d0), spill(8)}};
        EXPECT_DEATH(verify_transfer_sequence({swap, swap}, {partial}),
                     "overlapping JIT transfer extents");
        const std::array narrow{
            Transfer{GPR32Raw, spill(0), PhysicalLocation::reg(x0)}};
        EXPECT_DEATH(verify_transfer_sequence({narrow, adjacent}, {swap}),
                     "overlapping JIT transfer extents");
    }

    TEST(JitAllocationType, ByteExtentsWidenBeforeAddingAccessWidth)
    {
        EXPECT_EQ((StackExtent{INT32_MIN, 8}),
                  std::get<StackExtent>(storage(GPR64Raw, spill(INT32_MIN))));
        EXPECT_EQ((StackExtent{INT32_MAX, 16}),
                  std::get<StackExtent>(storage(SIMD128, spill(INT32_MAX))));
        EXPECT_TRUE(interferes(storage(SIMD128, spill(INT32_MAX - 4)),
                               storage(GPR64Raw, spill(INT32_MAX))));
    }

    TEST(JitAllocationType, ScratchRolesAreReservedAcrossWidths)
    {
        for(AllocationType type:
            {GPR32Raw, GPR64Raw, GPR64Tagged, SIMD64, SIMD128})
        {
            const ScratchPair pair = scratch_for(scratch, type);
            const ScratchPair expected =
                type == GPR32Raw || type == GPR64Raw || type == GPR64Tagged
                    ? scratch.gpr
                    : scratch.simd;
            EXPECT_EQ(expected.saved, pair.saved);
            EXPECT_EQ(expected.temporary, pair.temporary);
            for(AllocationType other:
                {GPR32Raw, GPR64Raw, GPR64Tagged, SIMD64, SIMD128})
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
        const PhysicalRegister saved = scratch_for(scratch, GPR32Raw).saved;
        const ScratchPair aliased{saved, scratch_for(scratch, GPR64Raw).saved};
        EXPECT_DEATH(
            (void)RegisterClassDefinition(RegisterClass::GPR, {}, aliased),
            "scratch registers must be distinct");
        const std::array order{x0, x1, saved};
        EXPECT_DEATH(
            (void)RegisterClassDefinition(RegisterClass::GPR, order,
                                          scratch_for(scratch, GPR64Raw)),
            "scratch register is also allocatable");
    }
}  // namespace cl::jit
