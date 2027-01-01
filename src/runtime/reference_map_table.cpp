#include "runtime/reference_map_table.h"

#include "runtime/fatal.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <utility>

namespace cl
{
    const uint32_t *ReferenceMapTable::lookup(MachineAddress return_pc) const
    {
        auto entry = std::ranges::lower_bound(entries_, return_pc, {},
                                              &ReferenceMapEntry::pc);
        if(entry == entries_.end() || entry->pc != return_pc)
            fatal("missing reference map for continuation");
        return entry->map;
    }

    Result<void, ReferenceMapError>
    ReferenceMapTableBuilder::add(MachineAddress pc,
                                  std::span<const int32_t> stack_slots,
                                  uint32_t register_mask)
    {
        int32_t highest = 0;
        size_t count = 0;
        if(!stack_slots.empty())
        {
            const auto [low, high] = std::ranges::minmax(stack_slots);
            highest = high;
            count = static_cast<size_t>(int64_t(high) - low) / 32 + 1;
        }
        const size_t record_words = 1 + (register_mask != 0) + count;
        if(!std::in_range<int16_t>(highest) ||
           count > reference_map_detail::MaxBitmapWords ||
           maps_.size() > std::numeric_limits<uint32_t>::max() - record_words)
            return Result<void, ReferenceMapError>::error(
                ReferenceMapError::TooLarge);

        const uint32_t offset = static_cast<uint32_t>(maps_.size());
        const uint32_t header = static_cast<uint16_t>(highest) |
                                (static_cast<uint32_t>(count) << 16);
        maps_.resize(maps_.size() + record_words);
        maps_[offset] =
            header |
            (register_mask != 0 ? reference_map_detail::HasRegisters : 0);
        if(register_mask != 0)
            maps_[offset + 1] = register_mask;
        const size_t start = maps_.size() - count;
        for(int32_t slot: stack_slots)
        {
            const size_t bit = static_cast<size_t>(int64_t(highest) - slot);
            maps_[start + bit / 32] |= uint32_t{1} << (bit % 32);
        }
        entries_.push_back({pc, offset});
        return Result<void, ReferenceMapError>::ok();
    }

    ReferenceMapTable ReferenceMapTableBuilder::finalize()
    {
        if(entries_.empty())
            return {};

        std::ranges::sort(entries_, {}, &PendingEntry::pc);
        if(std::ranges::adjacent_find(entries_, std::ranges::equal_to{},
                                      &PendingEntry::pc) != entries_.end())
            fatal("duplicate reference map continuation");

        ReferenceMapTable table;
        std::unique_ptr<uint32_t[]> maps =
            std::make_unique_for_overwrite<uint32_t[]>(maps_.size());
        std::ranges::copy(maps_, maps.get());
        table.maps_ = std::move(maps);
        table.entries_.reserve(entries_.size());
        for(const PendingEntry &entry: entries_)
            table.entries_.push_back(
                {entry.pc, table.maps_.get() + entry.map_offset});

        entries_.clear();
        maps_.clear();
        return table;
    }
}  // namespace cl
