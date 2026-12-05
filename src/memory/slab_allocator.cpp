#include "memory/slab_allocator.h"

#include "runtime/fatal.h"

#include <sys/mman.h>

namespace cl
{
    SlabAllocator::SlabAllocator(size_t _slab_size) : slab_size(_slab_size)
    {
        void *addr = mmap(nullptr, slab_size, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANON, -1, 0);
        if(addr == MAP_FAILED)
        {
            fatal("failed to allocate slab");
        }
        start_ptr = reinterpret_cast<char *>(addr);
        assert(reinterpret_cast<uintptr_t>(start_ptr) % SlabLookupGranuleSize ==
               0);
    }

    SlabAllocator::~SlabAllocator() { munmap(start_ptr, slab_size); }

    void SlabAllocator::initialize(SlabMode mode, size_t offset, size_t stride)
    {
        assert(mode_ == SlabMode::Uninitialized);
        assert(mode != SlabMode::Uninitialized);
        assert(stride == 0);
        assert(offset < value_ptr_granularity && offset < slab_size);
        (void)stride;
        curr_ptr = start_ptr + offset;
        char *mapping_end = start_ptr + slab_size;
        size_t usable_bytes = static_cast<size_t>(mapping_end - curr_ptr);
        usable_bytes -= usable_bytes % value_ptr_granularity;
        allocation_end_ptr = curr_ptr + usable_bytes;
        first_object_header = curr_ptr;
        if(mode == SlabMode::TrackedBump)
        {
            valid_object_bitmap = {};
        }
#ifndef NDEBUG
        mode_ = mode;
#endif
    }

    void SlabAllocator::tracked_bump_deinitialize()
    {
        assert(!tracked_bump_has_reclaim_blockers());
        clear_bump_state();
    }

    void SlabAllocator::bump_deinitialize()
    {
        assert(mode_ == SlabMode::Bump);
        clear_bump_state();
    }

    void SlabAllocator::clear_bump_state()
    {
        curr_ptr = nullptr;
        allocation_end_ptr = nullptr;
        first_object_header = nullptr;
#ifndef NDEBUG
        mode_ = SlabMode::Uninitialized;
#endif
    }

}  // namespace cl
