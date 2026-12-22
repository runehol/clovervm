#include "verification.h"

#include "format.h"

#include <gtest/gtest.h>

namespace cl::jit::differential
{
    namespace
    {
        using enum AllocationType;
        const PhysicalLocation x1 =
            PhysicalLocation::reg({RegisterClass::GPR, 1});
        const PhysicalLocation x2 =
            PhysicalLocation::reg({RegisterClass::GPR, 2});
        const PhysicalLocation d3 =
            PhysicalLocation::reg({RegisterClass::SIMD, 3});
        const PhysicalLocation slot =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -1});
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -1});
    }  // namespace

    TEST(JitMaterializerVerification, SwapRestoresIdentityButKeepsRequirements)
    {
        const Sequence swap = {{{GPR64, x1, x2}, {GPR64, x2, x1}}};
        const Summary summary = summarize(swap, swap);
        EXPECT_TRUE(summary.origins.empty());
        EXPECT_EQ(2u, summary.requirements.size());
        EXPECT_EQ(storage(GPR64, x1), summary.origin(storage(GPR64, x1)));
    }

    TEST(JitMaterializerVerification, ParallelFanOutReadsBeforeAliasedOverwrite)
    {
        const Sequence exit = {{{GPR64, x1, slot}}};
        const Sequence arm = {
            {{SIMD64, d3, alias}, {GPR64, alias, x2}, {GPR64, slot, x1}}};
        const Summary summary = summarize(exit, arm);
        ASSERT_EQ(2u, summary.origins.size());
        EXPECT_EQ(storage(GPR64, x1), summary.origin(storage(GPR64, x2)));
        EXPECT_EQ(storage(SIMD64, d3), summary.origin(storage(SIMD64, slot)));
        ASSERT_EQ(2u, summary.requirements.size());
        EXPECT_EQ(storage(GPR64, x1), summary.requirements[0].source);
        EXPECT_EQ(GPR64, summary.requirements[0].type);
        EXPECT_EQ(storage(SIMD64, d3), summary.requirements[1].source);
        EXPECT_EQ(SIMD64, summary.requirements[1].type);
    }

    TEST(JitMaterializerVerification, MixedCycleUsesIncomingSlotTypes)
    {
        const PhysicalLocation other =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -2});
        const Sequence cycle = {{{GPR64, slot, other}, {SIMD64, other, alias}}};
        const Summary summary = summarize({}, cycle);
        EXPECT_EQ(storage(GPR64, slot), summary.origin(storage(GPR64, other)));
        EXPECT_EQ(storage(SIMD64, other),
                  summary.origin(storage(SIMD64, slot)));
        EXPECT_THROW(summarize(cycle, cycle), FormatError);
    }

    TEST(JitMaterializerVerification, RejectsIncompatibleReadEvenIfOverwritten)
    {
        const Sequence first = {{{GPR64, x1, slot}}};
        const PhysicalLocation d4 =
            PhysicalLocation::reg({RegisterClass::SIMD, 4});
        const Sequence second = {{{SIMD64, alias, d3}}, {{SIMD64, d4, d3}}};
        EXPECT_THROW(summarize(first, second), FormatError);
    }
}  // namespace cl::jit::differential
