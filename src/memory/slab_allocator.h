#ifndef CL_SLAB_ALLOCATOR_H
#define CL_SLAB_ALLOCATOR_H

#include "memory/heap_constants.h"
#include "object_model/value.h"
#include <array>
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
    };

    class SlabAllocator
    {
    public:
        static constexpr size_t ValidObjectBitmapGranule = 32;
        static constexpr size_t ValidObjectBitmapBits =
            DefaultSlabSize / ValidObjectBitmapGranule;
        static constexpr size_t ValidObjectBitmapWords =
            (ValidObjectBitmapBits + 63) / 64;

        explicit SlabAllocator(size_t slab_size);
        ~SlabAllocator();

        SlabAllocator(const SlabAllocator &) = delete;
        SlabAllocator &operator=(const SlabAllocator &) = delete;

        void initialize(SlabMode mode, size_t offset, size_t stride = 0);
        void tracked_bump_deinitialize();
        // The caller has retired the entire slab.
        void bump_deinitialize();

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
            return first_object_header;
        }

        void tracked_bump_mark_valid_object(HeapObject *obj);
        void tracked_bump_clear_valid_object(HeapObject *obj)
        {
            size_t bit_idx = valid_object_bit_index(obj);
            uint64_t mask = uint64_t(1) << (bit_idx % 64);
            uint64_t &word = valid_object_bitmap[bit_idx / 64];
            assert((word & mask) != 0);
            word &= ~mask;
        }

        bool tracked_bump_has_valid_objects() const
        {
            assert(mode_ == SlabMode::TrackedBump);
            for(uint64_t word: valid_object_bitmap)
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
            for(uint64_t word: valid_object_bitmap)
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

            for(size_t word_idx = 0; word_idx < valid_object_bitmap.size();
                ++word_idx)
            {
                uint64_t word = valid_object_bitmap[word_idx];
                while(word != 0)
                {
                    unsigned bit_in_word =
                        static_cast<unsigned>(std::countr_zero(word));
                    size_t bit_idx = word_idx * 64 + bit_in_word;
                    assert(bit_idx < ValidObjectBitmapBits);
                    char *header = first_object_header +
                                   bit_idx * ValidObjectBitmapGranule;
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
            return static_cast<size_t>(curr_ptr - first_object_header);
        }

    private:
        void clear_bump_state();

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
            assert(first_object_header != nullptr);
            char *object_header = reinterpret_cast<char *>(obj);
            assert(object_header >= first_object_header);
            assert(object_header < allocation_end_ptr);
            uintptr_t delta =
                static_cast<uintptr_t>(object_header - first_object_header);
            assert(delta % ValidObjectBitmapGranule == 0);
            size_t bit_idx = delta / ValidObjectBitmapGranule;
            assert(bit_idx < ValidObjectBitmapBits);
            return bit_idx;
        }

        char *start_ptr;
        char *curr_ptr = nullptr;
        char *allocation_end_ptr = nullptr;
        char *first_object_header = nullptr;
        size_t slab_size;
        // Initialized when the slab enters TrackedBump mode.
        std::array<uint64_t, ValidObjectBitmapWords> valid_object_bitmap;
        uint32_t n_slab_pins = 0;
        SlabMode mode_ = SlabMode::Uninitialized;
    };

    inline void SlabAllocator::tracked_bump_mark_valid_object(HeapObject *obj)
    {
        assert(obj != nullptr);
        assert(reinterpret_cast<char *>(obj) >= start_ptr);
        assert(reinterpret_cast<char *>(obj) < allocation_end_ptr);

        size_t bit_idx = valid_object_bit_index(obj);
        uint64_t mask = uint64_t(1) << (bit_idx % 64);
        uint64_t &word = valid_object_bitmap[bit_idx / 64];
        assert((word & mask) == 0);
        word |= mask;
    }

}  // namespace cl

#endif  // CL_SLAB_ALLOCATOR_H
