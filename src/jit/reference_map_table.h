#ifndef CL_JIT_REFERENCE_MAP_TABLE_H
#define CL_JIT_REFERENCE_MAP_TABLE_H

#include "jit/code_cache_types.h"
#include "util/result.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace cl::jit
{
    struct ReferenceMapView
    {
        int16_t highest_slot;
        uint32_t register_mask;
        std::span<const uint32_t> stack_bitmap;
    };

    namespace reference_map_detail
    {
        // Header bits 0-15 hold the signed highest slot, 16-30 the bitmap
        // word count and 31 the presence of a register mask after the header.
        inline constexpr uint32_t HasRegisters = 1u << 31;
        inline constexpr uint32_t MaxBitmapWords = (HasRegisters - 1) >> 16;
    }  // namespace reference_map_detail

    // The view borrows the record starting at map. Bit i selects
    // fp[highest_slot - i].
    inline ReferenceMapView decode_reference_map(const uint32_t *map)
    {
        const uint32_t header = *map++;
        const uint32_t mask =
            (header & reference_map_detail::HasRegisters) ? *map++ : 0;
        const uint32_t count =
            (header >> 16) & reference_map_detail::MaxBitmapWords;
        return {static_cast<int16_t>(header), mask, {map, count}};
    }

    class ReferenceMapTable
    {
    public:
        // The returned header and its following words belong to this table.
        const uint32_t *lookup(MachineAddress return_pc) const;
        bool empty() const { return entries_.empty(); }

    private:
        friend class ReferenceMapTableBuilder;
        struct Entry
        {
            MachineAddress pc;
            const uint32_t *map;  // Borrows a header in maps_.
        };
        static_assert(sizeof(Entry) == 16);

        std::unique_ptr<const uint32_t[]> maps_;
        std::vector<Entry> entries_;
    };

    class ReferenceMapTableBuilder
    {
    public:
        [[nodiscard]] Result<void, JitCodeError>
        add(MachineAddress pc, std::span<const int32_t> stack_slots,
            uint32_t register_mask = 0);
        ReferenceMapTable finalize();

    private:
        struct PendingEntry
        {
            MachineAddress pc;
            uint32_t map_offset;
        };

        std::vector<PendingEntry> entries_;
        std::vector<uint32_t> maps_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_REFERENCE_MAP_TABLE_H
