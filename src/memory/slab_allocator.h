#ifndef CL_SLAB_ALLOCATOR_H
#define CL_SLAB_ALLOCATOR_H

#include "memory/heap_constants.h"
#include "memory/slab_bitmap.h"
#include "object_model/value.h"
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <type_traits>

namespace cl
{
    enum class SlabMode
    {
        Uninitialized,
        TrackedBump,
        Bump,
        Stable,
    };

    enum class StableSlabOccupancy
    {
        Full,
        Partial,
        Empty,
    };

    class SlabAllocator
    {
    public:
        static constexpr size_t ValidObjectBitmapGranule =
            value_ptr_granularity;
        static constexpr size_t ValidObjectBitmapBits =
            DefaultSlabSize / ValidObjectBitmapGranule;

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
        void tracked_bump_deinitialize();
        // The caller has retired the entire slab.
        void bump_deinitialize();
        // Every slot must have been released and users must have dropped the
        // slab.
        void stable_deinitialize();

        size_t size() const { return slab_size; }
        bool is_initialized() const { return mode_ != SlabMode::Uninitialized; }

        void tracked_bump_add_active_allocator_pin()
        {
            assert(mode_ == SlabMode::TrackedBump);
            ++n_slab_pins;
        }
        void tracked_bump_drop_active_allocator_pin()
        {
            assert(mode_ == SlabMode::TrackedBump);
            assert(n_slab_pins > 0);
            --n_slab_pins;
        }
        void tracked_bump_add_epoch_discovery_pin()
        {
            assert(mode_ == SlabMode::TrackedBump);
            ++n_slab_pins;
        }
        void tracked_bump_drop_epoch_discovery_pin()
        {
            assert(mode_ == SlabMode::TrackedBump);
            assert(n_slab_pins > 0);
            --n_slab_pins;
        }
        uint32_t slab_pin_count() const { return n_slab_pins; }

        char *start() const { return start_ptr; }
        char *end() const { return start_ptr + slab_size; }
        char *tracked_bump_first_object_slot() const
        {
            assert(mode_ == SlabMode::TrackedBump);
            return first_slot;
        }

        void tracked_bump_mark_valid_object(HeapObject *obj);
        void tracked_bump_clear_valid_object(HeapObject *obj)
        {
            size_t bit_idx = valid_object_bit_index(obj);
            assert(bitmap.test(bit_idx));
            bitmap.clear(bit_idx);
        }

        bool tracked_bump_has_valid_objects() const
        {
            assert(mode_ == SlabMode::TrackedBump);
            for(uint64_t word: bitmap.words())
            {
                if(word != 0)
                {
                    return true;
                }
            }
            return false;
        }

        bool has_slab_pins() const { return n_slab_pins != 0; }

        bool tracked_bump_has_reclaim_blockers() const
        {
            assert(mode_ == SlabMode::TrackedBump);
            return has_slab_pins() || tracked_bump_has_valid_objects();
        }

        uint64_t tracked_bump_count_valid_objects_slow() const
        {
            assert(mode_ == SlabMode::TrackedBump);
            uint64_t count = 0;
            for(uint64_t word: bitmap.words())
            {
                count += std::popcount(word);
            }
            return count;
        }

        uint64_t count_valid_objects_if_tracked_bump_slow() const
        {
            if(mode_ != SlabMode::TrackedBump)
            {
                return 0;
            }
            return tracked_bump_count_valid_objects_slow();
        }

        template <typename Fn>
        void tracked_bump_for_each_valid_object(Fn &&fn) const
        {
            static_assert(std::is_invocable_v<Fn, HeapObject *>);
            assert(mode_ == SlabMode::TrackedBump);

            auto words = bitmap.words();
            for(size_t word_idx = 0; word_idx < words.size(); ++word_idx)
            {
                uint64_t word = words[word_idx];
                while(word != 0)
                {
                    unsigned bit_in_word =
                        static_cast<unsigned>(std::countr_zero(word));
                    size_t bit_idx =
                        word_idx * SlabBitmap::WordBits + bit_in_word;
                    assert(bit_idx < ValidObjectBitmapBits);
                    char *header =
                        first_slot + bit_idx * ValidObjectBitmapGranule;
                    assert(header >= start_ptr);
                    assert(header < allocation_end_ptr);
                    fn(reinterpret_cast<HeapObject *>(header));
                    word &= word - 1;
                }
            }
        }

        char *tracked_bump_allocate(size_t n_bytes)
        {
            assert(mode_ == SlabMode::TrackedBump);
            return allocate_from_cursor(n_bytes);
        }

        char *bump_allocate(size_t n_bytes)
        {
            assert(mode_ == SlabMode::Bump);
            return allocate_from_cursor(n_bytes);
        }

        size_t bump_bytes_reserved() const
        {
            assert(mode_ == SlabMode::TrackedBump || mode_ == SlabMode::Bump);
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
        StableSlabOccupancy stable_apply_sweep();

    private:
        void clear_bump_state();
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

        char *allocate_from_cursor(size_t n_bytes)
        {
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

        size_t valid_object_bit_index(HeapObject *obj) const
        {
            assert(mode_ == SlabMode::TrackedBump);
            assert(obj != nullptr);
            assert(first_slot != nullptr);
            char *object_header = reinterpret_cast<char *>(obj);
            assert(object_header >= first_slot);
            assert(object_header < allocation_end_ptr);
            uintptr_t delta =
                static_cast<uintptr_t>(object_header - first_slot);
            assert(delta % ValidObjectBitmapGranule == 0);
            size_t bit_idx = delta / ValidObjectBitmapGranule;
            assert(bit_idx < ValidObjectBitmapBits);
            return bit_idx;
        }

        char *start_ptr;
        char *curr_ptr = nullptr;
        char *allocation_end_ptr = nullptr;
        char *first_slot = nullptr;
        size_t slab_size;
        // Object-start bits in TrackedBump mode, free-slot bits in Stable mode.
        SlabBitmap bitmap;
        uint32_t n_slab_pins = 0;
        SlabMode mode_ = SlabMode::Uninitialized;
        bool participating_in_collection = false;
        size_t stable_stride = 0;
        size_t stable_slot_count = 0;
        size_t stable_word_count = 0;
        size_t stable_word_cursor = 0;
        // Valid only during participation. Do not initialize on slab
        // acquisition.
        SlabBitmap scratch_bitmap;
    };

    inline void SlabAllocator::tracked_bump_mark_valid_object(HeapObject *obj)
    {
        assert(obj != nullptr);
        assert(reinterpret_cast<char *>(obj) >= start_ptr);
        assert(reinterpret_cast<char *>(obj) < allocation_end_ptr);

        size_t bit_idx = valid_object_bit_index(obj);
        assert(!bitmap.test(bit_idx));
        bitmap.set(bit_idx);
    }

}  // namespace cl

#endif  // CL_SLAB_ALLOCATOR_H
