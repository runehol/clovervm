#ifndef CL_BUMP_HEAP_H
#define CL_BUMP_HEAP_H

#include <absl/functional/function_ref.h>

#include "memory/heap_constants.h"
#include "memory/slab_allocator.h"
#include <cassert>
#include <cstddef>
#include <vector>

namespace cl
{
    class AllocationPressure;
    class SlabPool;

    // The pool owns the mappings. The caller serializes access and retires
    // all objects before the heap returns its slabs.
    class BumpHeap
    {
    public:
        BumpHeap(SlabPool &pool, size_t allocation_offset,
                 AllocationPressure *pressure = nullptr);
        ~BumpHeap();

        BumpHeap(const BumpHeap &) = delete;
        BumpHeap &operator=(const BumpHeap &) = delete;
        BumpHeap(BumpHeap &&other) noexcept;
        BumpHeap &operator=(BumpHeap &&other) noexcept;

        // Requires an active heap, before release_slabs() or a move from it.
        char *allocate(size_t n_bytes)
        {
            if(char *result = cursor_.try_allocate_object(n_bytes))
                return result;
            return allocate_slow(n_bytes);
        }

        // Leaves the heap empty. All references into its slabs must be retired.
        void release_slabs() noexcept;

        // Reset a live nursery in place after retiring all its objects.
        // The retained cursor slab does not charge allocation pressure.
        void reset_after_collection();

        // Visits borrowed slabs synchronously. Keep the slab list unchanged
        // during the visit and the mappings alive while using their pointers.
        void visit_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor);

        // Slabs reusable by this pool, including any matching dedicated extent.
        size_t ordinary_slab_count() const { return ordinary_slab_count_; }

        // Includes alignment padding, but excludes unused slab space.
        size_t bytes_used() const
        {
            return current_slab == nullptr
                       ? 0
                       : accounted_bytes_ +
                             cursor_.bytes_from(current_slab->bump_start());
        }

    private:
        NOINLINE char *allocate_slow(size_t n_bytes);
        BumpCursor initialize_slab(SlabAllocator *slab,
                                   AllocationPressure *charge);
        void clear_slabs(SlabAllocator *retain) noexcept;
        void take_state(BumpHeap &other) noexcept;

        SlabPool *pool = nullptr;
        size_t allocation_offset = 0;
        AllocationPressure *pressure = nullptr;
        std::vector<SlabAllocator *> slabs;
        size_t ordinary_slab_count_ = 0;
        SlabAllocator *current_slab = nullptr;
        size_t accounted_bytes_ = 0;
        BumpCursor cursor_;
    };
}  // namespace cl

#endif  // CL_BUMP_HEAP_H
