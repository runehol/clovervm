#ifndef CL_SLAB_ALLOCATOR_H
#define CL_SLAB_ALLOCATOR_H

#include "memory/heap_constants.h"
#include "memory/slab_bitmap.h"
#include "object_model/value_tags.h"
#include "util/compiler.h"
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdlib>

namespace cl
{
    enum class SlabMode
    {
        Uninitialized,
        Bump,
        Stable,
    };

    enum class EvacuationSourceKind : uint8_t
    {
        None,
        Young,
        Old,
    };

    enum class StableSlabOccupancy
    {
        Full,
        Partial,
        Empty,
    };

    struct StableSweepResult
    {
        StableSlabOccupancy occupancy;
        size_t retired_bytes;
    };

    class SlabAllocator
    {
    public:
        explicit SlabAllocator(size_t slab_size);
        ~SlabAllocator();

        SlabAllocator(const SlabAllocator &) = delete;
        SlabAllocator &operator=(const SlabAllocator &) = delete;

        // Requires an object start in a live slab. A mapping larger than
        // DefaultSlabSize holds just one object at the initial offset.
        static SlabAllocator *from_object(const void *object)
        {
            uintptr_t address = reinterpret_cast<uintptr_t>(object);
            uintptr_t base = address & ~(DefaultSlabSize - 1);
            return *reinterpret_cast<SlabAllocator *const *>(base);
        }

        void initialize(SlabMode mode, size_t offset, size_t stride = 0);
        // The caller has retired the entire slab.
        void bump_deinitialize();
        // Every slot must have been released and users must have dropped the
        // slab.
        void stable_deinitialize();

        size_t size() const { return slab_size; }
        bool is_initialized() const { return mode_ != SlabMode::Uninitialized; }

        char *start() const { return start_ptr; }
        char *end() const { return start_ptr + slab_size; }
        // Count installed stable slots only. Bump and pooled slabs contribute
        // zero.
        size_t stable_allocated_slots_for_testing() const;

        char *bump_allocate(size_t n_bytes)
        {
            assert(mode_ == SlabMode::Bump);
            size_t remaining =
                static_cast<size_t>(allocation_end_ptr - curr_ptr);
            if(unlikely(n_bytes > remaining))
            {
                return nullptr;
            }
            char *result = curr_ptr;
            n_bytes = (n_bytes + value_ptr_granularity - 1) &
                      ~(value_ptr_granularity - 1);
            curr_ptr += n_bytes;
            return result;
        }

        size_t bump_bytes_reserved() const
        {
            assert(mode_ == SlabMode::Bump);
            return static_cast<size_t>(curr_ptr - first_slot);
        }

        char *stable_allocate()
        {
            assert(mode_ == SlabMode::Stable);
            uint64_t free_slots = bitmap.words()[stable_word_cursor];
            if(unlikely(free_slots == 0))
            {
                return stable_allocate_slow();
            }
            return stable_take_slot(free_slots);
        }

        // The caller has retired the object before releasing its slot.
        void stable_release_slot(char *slot);

        EvacuationSourceKind evacuation_source() const
        {
            return evacuation_source_;
        }
        void begin_evacuation(EvacuationSourceKind source);
        void end_evacuation()
        {
            assert(mode_ == SlabMode::Bump);
            assert(evacuation_source_ != EvacuationSourceKind::None);
            evacuation_source_ = EvacuationSourceKind::None;
        }

        void stable_begin_collection();
        void stable_end_collection()
        {
            assert(participating_in_collection);
            participating_in_collection = false;
        }

        bool is_participating_in_collection() const
        {
            return participating_in_collection;
        }

        SlabBitmap &stable_scratch_bitmap()
        {
            assert(participating_in_collection);
            return scratch_bitmap;
        }

        size_t stable_slot_index(const char *slot) const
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

        // A clear scratch bit keeps the slot occupied after publication.
        bool stable_try_mark(const char *slot)
        {
            assert(participating_in_collection);
            size_t index = stable_slot_index(slot);
            assert(!bitmap.test(index));
            bool first = scratch_bitmap.test(index);
            scratch_bitmap.clear(index);
            return first;
        }

        bool stable_is_marked(const char *slot) const
        {
            assert(participating_in_collection);
            size_t index = stable_slot_index(slot);
            assert(!bitmap.test(index));
            return !scratch_bitmap.test(index);
        }

        // Visit allocated slots that the completed sweep would free. The
        // visitor may retire their contents but must leave both bitmaps and
        // the slab's allocation state unchanged until the walk completes.
        template <typename Fn>
        void stable_for_each_dead_slot(Fn &&visitor) const
        {
            assert(mode_ == SlabMode::Stable);
            assert(participating_in_collection);
            assert(stable_sweep_is_valid());
            auto installed = bitmap.words();
            auto completed = scratch_bitmap.words();
            for(size_t i = 0; i < stable_word_count; ++i)
            {
                uint64_t dead = ~installed[i] & completed[i];
                while(dead != 0)
                {
                    size_t index =
                        i * SlabBitmap::WordBits + std::countr_zero(dead);
                    visitor(first_slot + index * stable_stride);
                    dead &= dead - 1;
                }
            }
        }

        // The caller has retired every allocated slot marked free in scratch.
        StableSweepResult stable_apply_sweep();

    private:
        void initialize_stable(size_t offset, size_t stride);
        void fill_stable_free_bitmap(SlabBitmap &free_slots) const;
        bool stable_sweep_is_valid() const;
        NOINLINE char *stable_allocate_slow();

        uint64_t stable_last_word_mask() const
        {
            size_t last_word_bits =
                stable_slot_count -
                (stable_word_count - 1) * SlabBitmap::WordBits;
            return UINT64_MAX >> (SlabBitmap::WordBits - last_word_bits);
        }

        char *stable_take_slot(uint64_t free_slots)
        {
            size_t bit = static_cast<size_t>(std::countr_zero(free_slots));
            bitmap.words()[stable_word_cursor] = free_slots & (free_slots - 1);
            size_t slot_index = stable_word_cursor * SlabBitmap::WordBits + bit;
            return first_slot + slot_index * stable_stride;
        }

        char *start_ptr;
        char *curr_ptr = nullptr;
        char *allocation_end_ptr = nullptr;
        char *first_slot = nullptr;
        size_t slab_size;
        // Set bits represent free slots in stable slabs.
        SlabBitmap bitmap;
        SlabMode mode_ = SlabMode::Uninitialized;
        bool participating_in_collection = false;
        EvacuationSourceKind evacuation_source_ = EvacuationSourceKind::None;
        size_t stable_stride = 0;
        size_t stable_slot_count = 0;
        size_t stable_word_count = 0;
        size_t stable_word_cursor = 0;
        // Valid only during participation. Do not initialize on slab
        // acquisition.
        SlabBitmap scratch_bitmap;
    };

}  // namespace cl

#endif  // CL_SLAB_ALLOCATOR_H
