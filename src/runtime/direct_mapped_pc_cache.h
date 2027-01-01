#ifndef CL_DIRECT_MAPPED_PC_CACHE_H
#define CL_DIRECT_MAPPED_PC_CACHE_H

#include "runtime/fatal.h"
#include "runtime/machine_address.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace cl
{
    // Publish every key before readers can see it. Writers require exclusive
    // access. Readers never refill buckets, even on successful slow lookups.
    template <typename T, size_t Capacity> class DirectMappedPcCache
    {
        static_assert(Capacity >= 2 && std::has_single_bit(Capacity));

        static constexpr uintptr_t Empty = 0;
        static constexpr uintptr_t Tombstone = UINTPTR_MAX;

        struct Entry
        {
            uintptr_t pc;
            const T *value;
        };
        static_assert(sizeof(Entry) == 16);

        static size_t bucket(uintptr_t pc)
        {
            constexpr unsigned shift = 64 - std::countr_zero(Capacity);
            return (pc * 0x9e3779b97f4a7c15ULL) >> shift;
        }

    public:
        // The payload is borrowed until the caller unpublishes it.
        void publish(MachineAddress pc, const T *value)
        {
            const uintptr_t key = pc.bits();
            if(key == Empty || key == Tombstone || !value)
                fatal("invalid PC cache entry");
            entries_[bucket(key)] = {key, value};
        }

        void unpublish(MachineAddress pc, const T *value)
        {
            const uintptr_t key = pc.bits();
            Entry &entry = entries_[bucket(key)];
            // A displaced key may still be live in the same bucket.
            if(entry.pc == key && entry.value == value)
                entry = {Tombstone, nullptr};
        }

        template <typename SlowLookup>
        const T *lookup(MachineAddress pc, SlowLookup &&slow_lookup) const
        {
            const uintptr_t key = pc.bits();
            const Entry &entry = entries_[bucket(key)];
            if(entry.pc == key)
                return entry.value;
            if(entry.pc == Empty)
                return nullptr;
            return slow_lookup(pc);
        }

    private:
        std::array<Entry, Capacity> entries_{};
    };
}  // namespace cl

#endif  // CL_DIRECT_MAPPED_PC_CACHE_H
