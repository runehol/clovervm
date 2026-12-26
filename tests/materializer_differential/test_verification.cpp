#include "verification.h"

#include "format.h"

#include <gtest/gtest.h>

#include <stdexcept>

namespace cl::jit::differential
{
    namespace
    {
        using enum AllocationType;
        constexpr MaterializationScratch scratch{
            {{RegisterClass::GPR, 16}, {RegisterClass::GPR, 17}},
            {{RegisterClass::SIMD, 30}, {RegisterClass::SIMD, 31}}};
        const PhysicalLocation x1 =
            PhysicalLocation::reg({RegisterClass::GPR, 1});
        const PhysicalLocation x2 =
            PhysicalLocation::reg({RegisterClass::GPR, 2});
        const PhysicalLocation d3 =
            PhysicalLocation::reg({RegisterClass::SIMD, 3});
        const PhysicalLocation slot =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -8});
        const PhysicalLocation other =
            PhysicalLocation::stack({StackLocationKind::SpillSlot, -16});
        const PhysicalLocation alias =
            PhysicalLocation::stack({StackLocationKind::LocalOrTemporary, -8});
    }  // namespace

    TEST(JitMaterializerVerification, SwapRestoresIdentityButKeepsRequirements)
    {
        const Sequence swap = {{{GPR64Raw, x1, x2}, {GPR64Raw, x2, x1}}};
        const Summary summary = summarize(swap, swap);
        EXPECT_TRUE(summary.origins.empty());
        EXPECT_EQ(2u, summary.requirements.size());
        EXPECT_EQ(storage(GPR64Raw, x1), summary.origin(storage(GPR64Raw, x1)));
    }

    TEST(JitMaterializerVerification, ParallelFanOutReadsBeforeAliasedOverwrite)
    {
        const Sequence exit = {{{GPR64Raw, x1, slot}}};
        const Sequence arm = {
            {{SIMD64, d3, alias}, {GPR64Raw, alias, x2}, {GPR64Raw, slot, x1}}};
        const Summary summary = summarize(exit, arm);
        ASSERT_EQ(2u, summary.origins.size());
        EXPECT_EQ(storage(GPR64Raw, x1), summary.origin(storage(GPR64Raw, x2)));
        EXPECT_EQ(storage(SIMD64, d3), summary.origin(storage(SIMD64, slot)));
        ASSERT_EQ(2u, summary.requirements.size());
        EXPECT_EQ(storage(GPR64Raw, x1), summary.requirements[0].source);
        EXPECT_EQ(GPR64Raw, summary.requirements[0].type);
        EXPECT_EQ(storage(SIMD64, d3), summary.requirements[1].source);
        EXPECT_EQ(SIMD64, summary.requirements[1].type);
    }

    TEST(JitMaterializerVerification, MixedCycleUsesIncomingSlotTypes)
    {
        const Sequence cycle = {
            {{GPR64Raw, slot, other}, {SIMD64, other, alias}}};
        const Summary summary = summarize({}, cycle);
        EXPECT_EQ(storage(GPR64Raw, slot),
                  summary.origin(storage(GPR64Raw, other)));
        EXPECT_EQ(storage(SIMD64, other),
                  summary.origin(storage(SIMD64, slot)));
        EXPECT_THROW(summarize(cycle, cycle), FormatError);
    }

    TEST(JitMaterializerVerification, RejectsIncompatibleReadEvenIfOverwritten)
    {
        const Sequence first = {{{GPR64Raw, x1, slot}}};
        const PhysicalLocation d4 =
            PhysicalLocation::reg({RegisterClass::SIMD, 4});
        const Sequence second = {{{SIMD64, alias, d3}}, {{SIMD64, d4, d3}}};
        EXPECT_THROW(summarize(first, second), FormatError);
    }

    TEST(JitMaterializerVerification, AcceptsRepeatedLoadsAndRegisterReuse)
    {
        const Summary input =
            summarize({{{GPR64Raw, slot, x1}, {GPR64Raw, alias, x2}}}, {});
        JointVerifier loads(input, scratch);
        loads.load(x1.reg(), alias.stack());
        loads.load(x2.reg(), slot.stack());
        loads.finish();

        JointVerifier reuse(input, scratch);
        reuse.load(x2.reg(), slot.stack());
        reuse.move(x1.reg(), x2.reg());
        reuse.finish();
    }

    TEST(JitMaterializerVerification, RejectsReadDiscardedByComposition)
    {
        const Summary input =
            summarize({{{GPR64Raw, slot, x1}}, {{GPR64Raw, x2, x1}}}, {});
        ASSERT_EQ(2u, input.requirements.size());
        JointVerifier verifier(input, scratch);
        EXPECT_THROW(verifier.load(scratch.gpr.saved, slot.stack()),
                     std::runtime_error);
    }

    TEST(JitMaterializerVerification, CancellationNeedsNoReadsOrWrites)
    {
        const Sequence swap = {{{GPR64Raw, x1, x2}, {GPR64Raw, x2, x1}}};
        const Summary input = summarize(swap, swap);
        JointVerifier verifier(input, scratch);
        verifier.finish();
        JointVerifier redundant(input, scratch);
        EXPECT_THROW(redundant.move(scratch.gpr.saved, x1.reg()),
                     std::runtime_error);
    }

    TEST(JitMaterializerVerification, RejectsUndefinedScratchAndCrossClassMoves)
    {
        const Summary input = summarize({{{GPR64Raw, x1, x2}}}, {});
        JointVerifier verifier(input, scratch);
        EXPECT_THROW(verifier.move(x2.reg(), scratch.gpr.saved),
                     std::runtime_error);
        EXPECT_THROW(verifier.move(d3.reg(), x1.reg()), std::runtime_error);
    }

    TEST(JitMaterializerVerification, RejectsWrongOriginWithCorrectWriteCount)
    {
        const Summary input =
            summarize({{{GPR64Raw, x1, x2}, {GPR64Raw, x2, x1}}}, {});
        JointVerifier verifier(input, scratch);
        verifier.move(x1.reg(), x2.reg());
        verifier.move(x2.reg(), x1.reg());
        EXPECT_THROW(verifier.finish(), std::runtime_error);
    }

    TEST(JitMaterializerVerification, RejectsDuplicateAndIdentityWrites)
    {
        const Summary input = summarize({{{GPR64Raw, x1, x2}}}, {});
        for(PhysicalRegister dst: {x1.reg(), x2.reg()})
        {
            JointVerifier verifier(input, scratch);
            verifier.move(dst, x1.reg());
            verifier.move(x2.reg(), x1.reg());
            EXPECT_THROW(verifier.finish(), std::runtime_error);
        }
    }

    TEST(JitMaterializerVerification, MixedCycleChecksTypeThroughStackOverwrite)
    {
        const Summary input =
            summarize({{{GPR64Raw, slot, other}, {SIMD64, other, alias}}}, {});
        JointVerifier verifier(input, scratch);
        verifier.load(scratch.simd.saved, other.stack());
        verifier.load(scratch.gpr.temporary, slot.stack());
        verifier.store(other.stack(), scratch.gpr.temporary);
        verifier.store(alias.stack(), scratch.simd.saved);
        verifier.finish();

        JointVerifier stale(input, scratch);
        stale.load(scratch.gpr.temporary, slot.stack());
        stale.store(other.stack(), scratch.gpr.temporary);
        EXPECT_THROW(stale.load(scratch.simd.saved, other.stack()),
                     std::runtime_error);
    }
}  // namespace cl::jit::differential
