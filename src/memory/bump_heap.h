#ifndef CL_BUMP_HEAP_H
#define CL_BUMP_HEAP_H

#include <absl/functional/function_ref.h>

#include "memory/bump_cursor.h"
#include "memory/slab_allocator.h"
#include <cstddef>
#include <vector>

namespace cl
{
    class AllocationPressure;
    class SlabPool;

    // The pool owns the mappings. The space retains its slabs even when
    // its allocating thread exits. Only the allocator holds the cursor.
    class BumpSpace
    {
    public:
        BumpSpace(SlabPool &pool, size_t allocation_offset,
                  AllocationPressure *pressure = nullptr);
        ~BumpSpace();
        BumpSpace(const BumpSpace &) = delete;
        BumpSpace &operator=(const BumpSpace &) = delete;

        // Visits borrowed slabs synchronously. Keep the inventory frozen.
        void visit_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor);
        size_t ordinary_slab_count() const { return ordinary_slab_count_; }
        // Includes dedicated extents and completed ordinary slabs.
        size_t accounted_bytes() const { return accounted_bytes_; }
        bool is_retired() const { return current_slab == nullptr; }
        void release_retired_slabs() noexcept;

    private:
        friend class BumpHeap;
        friend class YoungBumpAllocator;
        BumpSpace(BumpSpace &&other) noexcept;
        BumpSpace &operator=(BumpSpace &&other) noexcept;
        BumpCursor initialize();
        NOINLINE char *allocate_slow(BumpCursor &cursor, size_t n_bytes);
        size_t active_bytes(const BumpCursor &cursor) const
        {
            return cursor.bytes_from(current_slab->bump_start());
        }
        void retire(BumpCursor &cursor) noexcept;
        void reset_after_collection(BumpCursor &cursor);
        BumpCursor initialize_slab(SlabAllocator *slab,
                                   AllocationPressure *charge);
        void clear_slabs(SlabAllocator *retain) noexcept;
        void take_state(BumpSpace &other) noexcept;

        SlabPool *pool = nullptr;
        size_t allocation_offset = 0;
        AllocationPressure *pressure = nullptr;
        std::vector<SlabAllocator *> slabs;
        size_t ordinary_slab_count_ = 0;
        SlabAllocator *current_slab = nullptr;
        size_t accounted_bytes_ = 0;
    };

    // The old and immortal heaps own both the cursor and its storage.
    class BumpHeap
    {
    public:
        BumpHeap(SlabPool &pool, size_t offset,
                 AllocationPressure *pressure = nullptr)
            : space_(pool, offset, pressure), cursor_(space_.initialize())
        {
        }

        char *allocate(size_t bytes)
        {
            if(char *result = cursor_.try_allocate_object(bytes))
                return result;
            return space_.allocate_slow(cursor_, bytes);
        }

        BumpSpace &space() { return space_; }
        void visit_slabs(absl::FunctionRef<void(SlabAllocator &)> visitor)
        {
            space_.visit_slabs(visitor);
        }
        size_t ordinary_slab_count() const
        {
            return space_.ordinary_slab_count();
        }
        size_t bytes_used() const
        {
            return space_.is_retired() ? 0
                                       : space_.accounted_bytes() +
                                             space_.active_bytes(cursor_);
        }
        void release_slabs() noexcept
        {
            cursor_ = {};
            space_.clear_slabs(nullptr);
        }
        void reset_after_collection()
        {
            space_.reset_after_collection(cursor_);
        }

    private:
        BumpSpace space_;
        BumpCursor cursor_;
    };

    // Embedded in a nonmovable ThreadState. The VM outlives this borrow.
    class YoungBumpAllocator
    {
    public:
        static constexpr size_t cursor_offset()
        {
            return offsetof(YoungBumpAllocator, cursor_);
        }
        explicit YoungBumpAllocator(BumpSpace &space)
            : cursor_(space.initialize()), space_(&space)
        {
        }
        ~YoungBumpAllocator() { space_->retire(cursor_); }

        char *allocate(size_t bytes)
        {
            if(char *result = cursor_.try_allocate_object(bytes))
                return result;
            return space_->allocate_slow(cursor_, bytes);
        }

        size_t active_bytes() const { return space_->active_bytes(cursor_); }
        size_t bytes_used() const
        {
            return space_->accounted_bytes() + active_bytes();
        }
        BumpSpace &space() { return *space_; }
        void reset_after_collection()
        {
            space_->reset_after_collection(cursor_);
        }

    private:
        BumpCursor cursor_;
        BumpSpace *space_;
    };
}  // namespace cl
#endif
