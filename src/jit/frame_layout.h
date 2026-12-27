#ifndef CL_JIT_FRAME_LAYOUT_H
#define CL_JIT_FRAME_LAYOUT_H

#include "jit/physical_location.h"
#include "jit/resolved_location.h"

#include <cstdint>

namespace cl::jit
{
    class FrameLayout
    {
    public:
        // Counts are in eight-byte slots before area alignment. Incoming and
        // outgoing counts include only arguments passed on the stack.
        FrameLayout(uint32_t incoming_slots, uint32_t spill_slots,
                    uint32_t outgoing_slots);

        uint32_t incoming_slots() const { return incoming_slots_; }
        uint32_t spill_slots() const { return spill_slots_; }
        uint32_t outgoing_slots() const { return outgoing_slots_; }

        // Reservation below FP, including alignment padding.
        uint32_t frame_size_in_slots() const;

        StackOffset project(StackLocation location) const;
        ResolvedLocation project(PhysicalLocation location) const
        {
            if(location.is_register())
                return ResolvedLocation::reg(location.reg());
            return ResolvedLocation::stack(project(location.stack()));
        }

        StackLocation unproject(StackOffset offset) const;
        PhysicalLocation unproject(ResolvedLocation location) const;

    private:
        uint32_t incoming_slots_;
        uint32_t spill_slots_;
        uint32_t outgoing_slots_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_FRAME_LAYOUT_H
