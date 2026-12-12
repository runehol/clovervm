#ifndef CL_GC_STABLE_SPACES_H
#define CL_GC_STABLE_SPACES_H

#include "memory/slab_allocator.h"

#include <span>
#include <vector>

namespace cl
{
    class StableHeap;
}

namespace cl::gc
{
    // Borrows distinct heaps for one collection. Keep them quiescent during
    // preparation and retain their slabs until the attachments are removed.
    // Allocation may add slabs afterwards. Those slabs have no scratch bitmap.
    class StableSpaces
    {
    public:
        explicit StableSpaces(std::span<StableHeap *const> heaps);
        ~StableSpaces();

        StableSpaces(const StableSpaces &) = delete;
        StableSpaces &operator=(const StableSpaces &) = delete;

        static SlabBitmap *free_bitmap(const SlabAllocator &slab)
        {
            return static_cast<SlabBitmap *>(slab.get_collection_data());
        }

    private:
        struct Entry
        {
            SlabAllocator *slab;
            SlabBitmap free_slots;
        };

        std::vector<StableHeap *> heaps_;
        std::vector<Entry> entries_;
    };
}  // namespace cl::gc

#endif  // CL_GC_STABLE_SPACES_H
