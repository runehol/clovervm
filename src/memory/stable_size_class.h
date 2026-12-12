#ifndef CL_STABLE_SIZE_CLASS_H
#define CL_STABLE_SIZE_CLASS_H

#include "memory/slab_allocator.h"

#include <absl/functional/function_ref.h>

#include <cstddef>
#include <functional>
#include <vector>

namespace cl
{
    class SlabPool;

    using FreeBitmapForSlab =
        absl::FunctionRef<std::reference_wrapper<const SlabBitmap>(
            const SlabAllocator &)>;

    // The pool outlives the size class. The caller serializes access and
    // completes a final sweep that retires all slots before destruction.
    class StableSizeClass
    {
    public:
        StableSizeClass(SlabPool &pool, size_t stride);
        ~StableSizeClass();

        StableSizeClass(const StableSizeClass &) = delete;
        StableSizeClass &operator=(const StableSizeClass &) = delete;

        char *allocate()
        {
            if(current_slab != nullptr)
            {
                if(char *slot = current_slab->stable_allocate())
                {
                    return slot;
                }
            }
            return allocate_slow();
        }

        // Visits all slabs, including full ones. Keep the class quiescent
        // while visiting and while building its sweep bitmaps.
        void visit_slabs(
            absl::FunctionRef<void(const SlabAllocator &)> visitor) const;
        void
        visit_mutable_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor);

        // The callback supplies the completed bitmap for each slab. Slots
        // being freed have already been retired. The bitmap stays alive
        // through the copy. The callback must not throw or re-enter the class.
        void apply_sweep(FreeBitmapForSlab free_bitmap_for);

    private:
        NOINLINE char *allocate_slow();

        SlabPool &pool;
        size_t stride;
        std::vector<SlabAllocator *> slabs;
        std::vector<SlabAllocator *> available_slabs;
        SlabAllocator *current_slab = nullptr;
    };
}  // namespace cl

#endif  // CL_STABLE_SIZE_CLASS_H
