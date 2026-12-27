#include "jit/frame_layout.h"

#include "bytecode/code_object.h"
#include "runtime/fatal.h"

#include <cassert>
#include <cstdint>
#include <limits>
#include <utility>

namespace cl::jit
{
    namespace
    {
        constexpr int64_t SlotBytes = sizeof(Value);
        constexpr int64_t HeaderBytes = FrameHeaderSize * SlotBytes;

        // Keep both the spill base and the call-time SP 16-byte aligned.
        constexpr int64_t aligned_slots(int64_t slots)
        {
            constexpr int64_t alignment = FrameAlignmentBytes / SlotBytes;
            return (slots + alignment - 1) & -alignment;
        }
    }  // namespace

    FrameLayout::FrameLayout(uint32_t incoming_slots, uint32_t spill_slots,
                             uint32_t outgoing_slots)
        : incoming_slots_(incoming_slots), spill_slots_(spill_slots),
          outgoing_slots_(outgoing_slots)
    {
        const int64_t above = HeaderBytes + incoming_slots * SlotBytes;
        const int64_t below =
            (aligned_slots(spill_slots) + aligned_slots(outgoing_slots)) *
            SlotBytes;
        if(above - 1 > std::numeric_limits<int32_t>::max() ||
           -below < std::numeric_limits<int32_t>::min())
            fatal("JIT frame offsets exceed the signed 32-bit range");
    }

    uint32_t FrameLayout::frame_size_in_slots() const
    {
        return static_cast<uint32_t>(aligned_slots(spill_slots_) +
                                     aligned_slots(outgoing_slots_));
    }

    StackOffset FrameLayout::project(StackLocation location) const
    {
        // Only outgoing arguments are relative to the call-time SP.
        int64_t bytes = location.byte_offset();
        if(location.kind() == StackLocationKind::OutgoingCallArgument)
            bytes -= frame_size_in_slots() * SlotBytes;
        assert(std::in_range<int32_t>(bytes));
        const StackOffset offset(static_cast<int32_t>(bytes));
        assert(unproject(offset) == location);
        return offset;
    }

    ResolvedLocation FrameLayout::project(PhysicalLocation location) const
    {
        if(location.is_register())
            return ResolvedLocation::reg(location.reg());
        return ResolvedLocation::stack(project(location.stack()));
    }

    StackLocation FrameLayout::unproject(StackOffset offset) const
    {
        const int32_t bytes = offset.byte_offset();
        if(bytes >= HeaderBytes)
        {
            assert(bytes < HeaderBytes + incoming_slots_ * SlotBytes);
            return {StackLocationKind::IncomingParameter, bytes};
        }
        if(bytes >= 0)
            return {StackLocationKind::FrameHeader, bytes};
        if(bytes >= -(spill_slots_ * SlotBytes))
            return {StackLocationKind::SpillSlot, bytes};

        const int64_t outgoing = bytes + frame_size_in_slots() * SlotBytes;
        assert(outgoing >= 0 && outgoing < outgoing_slots_ * SlotBytes);
        return {StackLocationKind::OutgoingCallArgument,
                static_cast<int32_t>(outgoing)};
    }

    PhysicalLocation FrameLayout::unproject(ResolvedLocation location) const
    {
        if(location.is_register())
            return PhysicalLocation::reg(location.reg());
        return PhysicalLocation::stack(unproject(location.stack()));
    }
}  // namespace cl::jit
