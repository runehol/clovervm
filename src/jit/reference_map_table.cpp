#include "jit/reference_map_table.h"

#include "runtime/fatal.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

namespace cl::jit
{
    namespace
    {
        constexpr uint16_t HasRegisters = 0x8000;
        constexpr uint16_t MaxBitmapWords = HasRegisters - 1;
    }  // namespace

    ReferenceMapView ReferenceMapTable::lookup(MachineAddress return_pc) const
    {
        auto entry =
            std::ranges::lower_bound(entries_, return_pc, {}, &Entry::pc);
        if(entry == entries_.end() || entry->pc != return_pc)
            fatal("missing JIT reference map for continuation");

        std::span<const uint32_t> words =
            std::span(pool_).subspan(entry->pool_offset);
        uint32_t mask = 0;
        if(entry->bitmap_words_and_flags & HasRegisters)
        {
            mask = words.front();
            words = words.subspan(1);
        }
        return {entry->highest_slot, mask,
                words.first(entry->bitmap_words_and_flags & MaxBitmapWords)};
    }

    Result<void, JitCodeError>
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
        auto &pool = table_.pool_;
        if(!std::in_range<int16_t>(highest) || count > MaxBitmapWords ||
           pool.size() > std::numeric_limits<uint32_t>::max() - count -
                             (register_mask != 0))
            return Result<void, JitCodeError>::error(
                JitCodeError::ReferenceMapTooLarge);

        const uint32_t offset = static_cast<uint32_t>(pool.size());
        uint16_t flags = static_cast<uint16_t>(count);
        if(register_mask != 0)
        {
            flags |= HasRegisters;
            pool.push_back(register_mask);
        }
        const size_t start = pool.size();
        pool.resize(start + count);
        for(int32_t slot: stack_slots)
        {
            const size_t bit = static_cast<size_t>(int64_t(highest) - slot);
            pool[start + bit / 32] |= uint32_t{1} << (bit % 32);
        }
        table_.entries_.push_back(
            {pc, offset, static_cast<int16_t>(highest), flags});
        return Result<void, JitCodeError>::ok();
    }

    ReferenceMapTable ReferenceMapTableBuilder::finalize()
    {
        auto &entries = table_.entries_;
        std::ranges::sort(entries, {}, &ReferenceMapTable::Entry::pc);
        if(std::ranges::adjacent_find(entries, std::ranges::equal_to{},
                                      &ReferenceMapTable::Entry::pc) !=
           entries.end())
            fatal("duplicate JIT reference map continuation");
        return std::exchange(table_, {});
    }
}  // namespace cl::jit
