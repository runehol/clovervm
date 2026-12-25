#ifndef CL_JIT_ALLOCATION_SPILL_REGION_H
#define CL_JIT_ALLOCATION_SPILL_REGION_H

#include "jit/allocation_type.h"
#include "jit/physical_location.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace cl::jit::allocation
{
    enum class SpillSizeClass : size_t
    {
        Bytes4,
        Bytes8,
        Bytes16,
        Count
    };

    // Signed byte displacement from the frame pointer. The caller supplies
    // the lower boundary of the ordinary frame and retains it for sizing.
    class SpillRegion
    {
    public:
        explicit SpillRegion(int32_t boundary) : boundary_(boundary) {}

        int32_t boundary() const { return boundary_; }

        size_t count(AllocationType type) const
        {
            return offsets_[size_class_index(type)].size();
        }

        // Indices are stable within an access width, across register classes.
        PhysicalLocation slot(AllocationType type, size_t index) const
        {
            const auto &offsets = offsets_[size_class_index(type)];
            assert(index < offsets.size());
            return location(offsets[index]);
        }

        bool contains(AllocationType type, StackLocation cell) const
        {
            if(cell.kind() != StackLocationKind::SpillSlot)
                return false;
            const auto &offsets = offsets_[size_class_index(type)];
            return std::ranges::binary_search(offsets, cell.byte_offset(),
                                              std::ranges::greater{});
        }

        [[nodiscard]] std::optional<PhysicalLocation>
        allocate(AllocationType type)
        {
            // Reserve at least eight bytes even for a four-byte access.
            // Round down to the reservation's power-of-two alignment.
            const int64_t size = std::max<int64_t>(8, byte_width(type));
            const int64_t offset = (int64_t(boundary_) - size) & -size;
            if(!std::in_range<int32_t>(offset))
                return std::nullopt;
            offsets_[size_class_index(type)].push_back(
                static_cast<int32_t>(offset));
            boundary_ = static_cast<int32_t>(offset);
            return location(boundary_);
        }

    private:
        static SpillSizeClass size_class(AllocationType type)
        {
            // Padding does not change which accesses may reuse the slot.
            switch(byte_width(type))
            {
                case 4:
                    return SpillSizeClass::Bytes4;
                case 8:
                    return SpillSizeClass::Bytes8;
                case 16:
                    return SpillSizeClass::Bytes16;
            }
            fatal("unsupported JIT spill slot width");
        }

        static size_t size_class_index(AllocationType type)
        {
            return static_cast<size_t>(size_class(type));
        }

        static PhysicalLocation location(int32_t offset)
        {
            return PhysicalLocation::stack(
                {StackLocationKind::SpillSlot, offset});
        }

        int32_t boundary_;
        std::array<std::vector<int32_t>,
                   static_cast<size_t>(SpillSizeClass::Count)>
            offsets_;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_SPILL_REGION_H
