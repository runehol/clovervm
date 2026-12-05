#ifndef CL_IMMORTAL_HEAP_H
#define CL_IMMORTAL_HEAP_H

#include "memory/heap_constants.h"
#include "memory/heap_construction.h"
#include <cstddef>

namespace cl
{
    class SlabAddressRegistry;
    class SlabPool;

    // The pool owns all mappings until shutdown. The caller serializes
    // allocation.
    class ImmortalHeap
    {
    public:
        ImmortalHeap(SlabPool &pool, SlabAddressRegistry &registry);

        ImmortalHeap(const ImmortalHeap &) = delete;
        ImmortalHeap &operator=(const ImmortalHeap &) = delete;

        HeapAllocation allocate(size_t n_bytes)
        {
            if(likely(n_bytes < LargeAllocationSize))
            {
                char *memory = current_slab->tracked_bump_allocate(n_bytes);
                if(likely(memory != nullptr))
                {
                    return {memory, current_slab};
                }
            }

            return allocate_slow(n_bytes);
        }

        // Includes alignment padding, but excludes unused slab space.
        size_t bytes_reserved_for_testing() const
        {
            return bytes_reserved_outside_current_slab +
                   current_slab->bump_bytes_reserved();
        }

    private:
        NOINLINE HeapAllocation allocate_slow(size_t n_bytes);
        SlabAllocator *initialize_slab(SlabAllocator *slab);

        SlabPool &pool;
        SlabAddressRegistry &registry;
        SlabAllocator *current_slab;
        size_t bytes_reserved_outside_current_slab = 0;
    };
}  // namespace cl

#endif  // CL_IMMORTAL_HEAP_H
