#ifndef CL_JIT_ALLOCATION_SPILL_REGION_H
#define CL_JIT_ALLOCATION_SPILL_REGION_H

#include "jit/allocation_type.h"
#include "jit/physical_location.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

namespace cl::jit::allocation
{
    // Signed byte displacement from the frame pointer. The caller supplies
    // the lower boundary of the ordinary frame and retains it for sizing.
    class SpillRegion
    {
    public:
        explicit SpillRegion(int32_t boundary) : boundary_(boundary) {}

        int32_t boundary() const { return boundary_; }

        [[nodiscard]] std::optional<PhysicalLocation>
        allocate(AllocationType type)
        {
            // Reserve at least eight bytes even for a four-byte access.
            // Round down to the reservation's power-of-two alignment.
            const int64_t size = std::max<int64_t>(8, byte_width(type));
            const int64_t offset = (int64_t(boundary_) - size) & -size;
            if(!std::in_range<int32_t>(offset))
                return std::nullopt;
            boundary_ = static_cast<int32_t>(offset);
            return PhysicalLocation::stack(
                {StackLocationKind::SpillSlot, boundary_});
        }

    private:
        int32_t boundary_;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPILL_REGION_H
