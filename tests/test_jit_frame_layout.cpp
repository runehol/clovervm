#include "jit/frame_layout.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

namespace cl::jit
{
    namespace
    {
        void check_projection(const FrameLayout &layout, StackLocation location,
                              int32_t expected_bytes)
        {
            const StackOffset offset(expected_bytes);
            EXPECT_EQ(offset, layout.project(location));
            EXPECT_EQ(location, layout.unproject(offset));

            const PhysicalLocation physical = PhysicalLocation::stack(location);
            const ResolvedLocation resolved = layout.project(physical);
            ASSERT_TRUE(resolved.is_stack());
            EXPECT_EQ(offset, resolved.stack());
            EXPECT_EQ(physical, layout.unproject(resolved));
        }
    }  // namespace

    TEST(JitFrameLayout, AlignsSpillsAndOutgoingArgumentsIndependently)
    {
        const FrameLayout layout(1, 3, 3);
        EXPECT_EQ(8u, layout.frame_size_in_slots());
        check_projection(layout, {StackLocationKind::IncomingParameter, 32},
                         32);
        check_projection(layout, {StackLocationKind::FrameHeader, 24}, 24);
        check_projection(layout, {StackLocationKind::FrameHeader, 0}, 0);
        check_projection(layout, {StackLocationKind::SpillSlot, -8}, -8);
        check_projection(layout, {StackLocationKind::SpillSlot, -24}, -24);
        check_projection(layout, {StackLocationKind::OutgoingCallArgument, 16},
                         -48);
        check_projection(layout, {StackLocationKind::OutgoingCallArgument, 0},
                         -64);
    }

    TEST(JitFrameLayout, ExcludesHeaderAndIncomingParametersFromReservation)
    {
        const FrameLayout empty(0, 0, 0);
        EXPECT_EQ(0u, empty.frame_size_in_slots());
        check_projection(empty, {StackLocationKind::FrameHeader, 0}, 0);

        const FrameLayout incoming(2, 0, 0);
        EXPECT_EQ(0u, incoming.frame_size_in_slots());
        check_projection(incoming, {StackLocationKind::IncomingParameter, 40},
                         40);

        const FrameLayout outgoing(0, 0, 2);
        EXPECT_EQ(2u, outgoing.frame_size_in_slots());
        check_projection(outgoing, {StackLocationKind::OutgoingCallArgument, 8},
                         -8);
    }

    TEST(JitFrameLayout, PreservesRegisters)
    {
        const FrameLayout layout(0, 0, 0);
        for(RegisterClass kind: {RegisterClass::GPR, RegisterClass::SIMD})
        {
            const PhysicalRegister reg(kind, 3);
            const PhysicalLocation physical = PhysicalLocation::reg(reg);
            const ResolvedLocation resolved = layout.project(physical);
            ASSERT_TRUE(resolved.is_register());
            EXPECT_EQ(reg, resolved.reg());
            EXPECT_EQ(physical, layout.unproject(resolved));
        }
    }

    TEST(JitFrameLayout, AcceptsExtremeRepresentableOffsets)
    {
        constexpr uint32_t slots = 1u << 28;
        constexpr int32_t lowest = std::numeric_limits<int32_t>::min();
        constexpr int32_t highest = std::numeric_limits<int32_t>::max() - 7;
        const FrameLayout layout(slots - 4, 0, slots);
        EXPECT_EQ(slots, layout.frame_size_in_slots());
        check_projection(
            layout, {StackLocationKind::IncomingParameter, highest}, highest);
        check_projection(layout, {StackLocationKind::OutgoingCallArgument, 0},
                         lowest);
        check_projection(
            layout, {StackLocationKind::OutgoingCallArgument, highest}, -8);

        const FrameLayout spills(0, slots, 0);
        check_projection(spills, {StackLocationKind::SpillSlot, lowest},
                         lowest);
    }
}  // namespace cl::jit
