#ifndef CL_SLAB_ADDRESS_REGISTRY_H
#define CL_SLAB_ADDRESS_REGISTRY_H

#include "memory/heap_constants.h"

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace cl
{
    class SlabAllocator;

    // Indexes slab mappings owned by the caller. Unregister a slab before
    // releasing its mapping or returning it to the empty cache.
    class SlabAddressRegistry
    {
    public:
        void register_slab(SlabAllocator &slab);
        void unregister_slab(SlabAllocator &slab);
        bool contains_address(const void *address) const;

        // The caller must exclude registry mutations and keep the returned
        // slab alive, as reclamation does at a committed safepoint.
        SlabAllocator *find_slab_unlocked(const void *address) const
        {
            auto it = slabs_by_address.find(key_for_address(address));
            return it == slabs_by_address.end() ? nullptr : it->second;
        }

    private:
        static uintptr_t key_for_address(const void *address)
        {
            return reinterpret_cast<uintptr_t>(address) >>
                   SlabLookupGranuleShift;
        }

        mutable std::mutex mutex;
        std::unordered_map<uintptr_t, SlabAllocator *> slabs_by_address;
    };
}  // namespace cl

#endif  // CL_SLAB_ADDRESS_REGISTRY_H
