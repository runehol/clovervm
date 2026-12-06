#include "memory/slab_address_registry.h"

#include "memory/slab_allocator.h"

#include <cassert>

namespace cl
{
    void SlabAddressRegistry::register_slab(SlabAllocator &slab)
    {
        assert(slab.is_initialized());
        assert(reinterpret_cast<uintptr_t>(slab.start()) %
                   SlabLookupGranuleSize ==
               0);
        const std::lock_guard<std::mutex> lock(mutex);
        uintptr_t first_key = key_for_address(slab.start());
        uintptr_t last_key = key_for_address(slab.end() - 1);
        for(uintptr_t key = first_key; key <= last_key; ++key)
        {
            bool inserted = slabs_by_address.emplace(key, &slab).second;
            assert(inserted);
            (void)inserted;
        }
    }

    void SlabAddressRegistry::unregister_slab(SlabAllocator &slab)
    {
        assert(slab.is_initialized());
        const std::lock_guard<std::mutex> lock(mutex);
        uintptr_t first_key = key_for_address(slab.start());
        uintptr_t last_key = key_for_address(slab.end() - 1);
        for(uintptr_t key = first_key; key <= last_key; ++key)
        {
            size_t erased = slabs_by_address.erase(key);
            assert(erased == 1);
            (void)erased;
        }
    }

    bool SlabAddressRegistry::contains_address(const void *address) const
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return find_slab_unlocked(address) != nullptr;
    }
}  // namespace cl
