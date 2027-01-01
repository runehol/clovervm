#ifndef CL_MACHINE_ADDRESS_RANGE_INDEX_H
#define CL_MACHINE_ADDRESS_RANGE_INDEX_H

#include "runtime/fatal.h"
#include "runtime/machine_address.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <vector>

namespace cl
{
    // Disjoint half-open ranges. Mutations require exclusive access.
    template <typename T> class MachineAddressRangeIndex
    {
    public:
        // The indexed object must stay alive at a stable address until removal.
        void insert(MachineAddress begin, MachineAddress end, T &object)
        {
            if(begin >= end)
                fatal("invalid machine address range");

            auto next =
                std::ranges::lower_bound(entries_, begin, {}, &Entry::begin);
            if((next != entries_.end() && next->begin < end) ||
               (next != entries_.begin() && std::prev(next)->end > begin))
                fatal("overlapping machine address ranges");

            entries_.insert(next, Entry{begin, end, std::addressof(object)});
        }

        void remove(MachineAddress begin)
        {
            auto entry =
                std::ranges::lower_bound(entries_, begin, {}, &Entry::begin);
            if(entry == entries_.end() || entry->begin != begin)
                fatal("missing machine address range");
            entries_.erase(entry);
        }

        T *lookup(MachineAddress pc) const
        {
            auto next =
                std::ranges::upper_bound(entries_, pc, {}, &Entry::begin);
            if(next == entries_.begin())
                return nullptr;
            const Entry &entry = *std::prev(next);
            return pc < entry.end ? entry.object : nullptr;
        }

    private:
        struct Entry
        {
            MachineAddress begin;
            MachineAddress end;
            T *object;
        };

        std::vector<Entry> entries_;
    };
}  // namespace cl

#endif  // CL_MACHINE_ADDRESS_RANGE_INDEX_H
