#include "memory/slab_allocator.h"

#include "runtime/fatal.h"

#include <algorithm>
#include <limits>
#include <sys/mman.h>

namespace cl
{
    SlabAllocator::SlabAllocator(size_t _slab_size) : slab_size(_slab_size)
    {
        // Pointer differences within the mapping must fit in ptrdiff_t.
        if(slab_size >
           static_cast<size_t>(std::numeric_limits<ptrdiff_t>::max()))
        {
            fatal("slab mapping is too large");
        }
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
        if(mode == SlabMode::Stable)
        {
            initialize_stable(offset, stride);
            mode_ = mode;
            return;
        }

        assert(stride == 0);
        assert(offset < value_ptr_granularity && offset < slab_size);
        curr_ptr = start_ptr + offset;
        char *mapping_end = start_ptr + slab_size;
        size_t usable_bytes = static_cast<size_t>(mapping_end - curr_ptr);
        usable_bytes -= usable_bytes % value_ptr_granularity;
        allocation_end_ptr = curr_ptr + usable_bytes;
        first_slot = curr_ptr;
        if(mode == SlabMode::TrackedBump)
        {
            bitmap = {};
        }
        mode_ = mode;
    }

    void SlabAllocator::initialize_stable(size_t offset, size_t stride)
    {
        if(unlikely(offset >= value_ptr_granularity || offset >= slab_size ||
                    stride == 0))
        {
            fatal("invalid stable slab layout");
        }
        assert(stride % value_ptr_granularity == 0);

        size_t slot_count = (slab_size - offset) / stride;
        if(unlikely(slot_count == 0 ||
                    slot_count > SlabBitmap::WordCount * SlabBitmap::WordBits))
        {
            fatal("stable slab slot count out of range");
        }

        first_slot = start_ptr + offset;
        stable_stride = stride;
        stable_slot_count = slot_count;
        stable_word_count =
            (slot_count + SlabBitmap::WordBits - 1) / SlabBitmap::WordBits;
        stable_word_cursor = 0;
        fill_stable_free_bitmap(bitmap);
    }

    SlabBitmap SlabAllocator::stable_all_free_bitmap() const
    {
        assert(mode_ == SlabMode::Stable);
        SlabBitmap free_slots;
        fill_stable_free_bitmap(free_slots);
        return free_slots;
    }

    void SlabAllocator::fill_stable_free_bitmap(SlabBitmap &free_slots) const
    {
        auto words = free_slots.words();
        auto last = words.begin() + stable_word_count - 1;
        std::fill(words.begin(), last, UINT64_MAX);
        *last = stable_last_word_mask();
        std::fill(last + 1, words.end(), 0);
    }

    char *SlabAllocator::stable_allocate_slow()
    {
        while(stable_word_cursor + 1 < stable_word_count)
        {
            uint64_t free_slots = bitmap.words()[++stable_word_cursor];
            if(free_slots != 0)
            {
                return stable_take_slot(free_slots);
            }
        }
        return nullptr;
    }

    size_t SlabAllocator::stable_slot_index(const char *slot) const
    {
        assert(mode_ == SlabMode::Stable);
        uintptr_t base = reinterpret_cast<uintptr_t>(first_slot);
        uintptr_t address = reinterpret_cast<uintptr_t>(slot);
        assert(address >= base);
        size_t delta = address - base;
        assert(delta % stable_stride == 0);
        size_t slot_index = delta / stable_stride;
        assert(slot_index < stable_slot_count);
        return slot_index;
    }

    void SlabAllocator::stable_release_slot(char *slot)
    {
        size_t slot_index = stable_slot_index(slot);
        assert(!bitmap.test(slot_index));
        bitmap.set(slot_index);
        stable_word_cursor =
            std::min(stable_word_cursor, slot_index / SlabBitmap::WordBits);
    }

    StableSlabOccupancy
    SlabAllocator::stable_apply_sweep(const SlabBitmap &free_slots)
    {
        assert(mode_ == SlabMode::Stable);
        auto words = free_slots.words();
        auto old_words = bitmap.words();
        size_t last_word = stable_word_count - 1;
        uint64_t last_mask = stable_last_word_mask();
        if((words[last_word] & ~last_mask) != 0 ||
           std::any_of(words.begin() + stable_word_count, words.end(),
                       [](uint64_t word) { return word != 0; }))
        {
            fatal("stable sweep bitmap has free padding bits");
        }

        bool has_free_slots = false;
        bool all_slots_free = true;
        for(size_t index = 0; index < stable_word_count; ++index)
        {
            uint64_t word = words[index];
            if((old_words[index] & ~word) != 0)
            {
                fatal("stable sweep retains an unallocated slot");
            }
            has_free_slots |= word != 0;
            all_slots_free &=
                word == (index == last_word ? last_mask : UINT64_MAX);
        }
        bitmap = free_slots;
        stable_word_cursor = 0;
        if(all_slots_free)
        {
            return StableSlabOccupancy::Empty;
        }
        return has_free_slots ? StableSlabOccupancy::Partial
                              : StableSlabOccupancy::Full;
    }

    void SlabAllocator::stable_deinitialize()
    {
        assert(mode_ == SlabMode::Stable);
        assert(std::all_of(bitmap.words().begin(),
                           bitmap.words().begin() + stable_word_count - 1,
                           [](uint64_t word) { return word == UINT64_MAX; }));
        assert(bitmap.words()[stable_word_count - 1] ==
               stable_last_word_mask());
        first_slot = nullptr;
        stable_stride = 0;
        stable_slot_count = 0;
        stable_word_count = 0;
        stable_word_cursor = 0;
        mode_ = SlabMode::Uninitialized;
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
        first_slot = nullptr;
        mode_ = SlabMode::Uninitialized;
    }

}  // namespace cl
