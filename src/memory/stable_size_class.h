#ifndef CL_STABLE_SIZE_CLASS_H
#define CL_STABLE_SIZE_CLASS_H

#include "memory/slab_allocator.h"
#include "object_model/value_tags.h"

#include <absl/functional/function_ref.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace cl
{
    class AllocationPressure;
    class SlabPool;

    // The pool outlives the size class. The caller serializes access and
    // completes a final sweep that retires all slots before destruction.
    class StableSizeClass
    {
    public:
        StableSizeClass(SlabPool &pool, size_t stride,
                        AllocationPressure *pressure = nullptr,
                        size_t offset = value_collectible_ptr_tag);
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

        // Publish participating slabs after all dead slots have been retired.
        // Return the number of bytes retired by this sweep.
        uint64_t apply_sweep();

    private:
        NOINLINE char *allocate_slow();

        SlabPool &pool;
        AllocationPressure *pressure;
        size_t stride;
        size_t offset;
        std::vector<SlabAllocator *> slabs;
        std::vector<SlabAllocator *> available_slabs;
        SlabAllocator *current_slab = nullptr;
    };
}  // namespace cl

#endif  // CL_STABLE_SIZE_CLASS_H
