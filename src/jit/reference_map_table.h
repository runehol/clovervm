#ifndef CL_JIT_REFERENCE_MAP_TABLE_H
#define CL_JIT_REFERENCE_MAP_TABLE_H

#include "jit/code_cache_types.h"
#include "util/result.h"

#include <cstdint>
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

    class ReferenceMapTable
    {
    public:
        // The view borrows this table. Bit i selects fp[highest_slot - i].
        ReferenceMapView lookup(MachineAddress return_pc) const;
        bool empty() const { return entries_.empty(); }

    private:
        friend class ReferenceMapTableBuilder;
        struct Entry
        {
            MachineAddress pc;
            uint32_t pool_offset;
            int16_t highest_slot;
            uint16_t bitmap_words_and_flags;
        };
        static_assert(sizeof(Entry) == 16);

        std::vector<Entry> entries_;
        // Offsets and lengths count words. An optional mask precedes the
        // bitmap.
        std::vector<uint32_t> pool_;
    };

    class ReferenceMapTableBuilder
    {
    public:
        [[nodiscard]] Result<void, JitCodeError>
        add(MachineAddress pc, std::span<const int32_t> stack_slots,
            uint32_t register_mask = 0);
        ReferenceMapTable finalize();

    private:
        ReferenceMapTable table_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_REFERENCE_MAP_TABLE_H
