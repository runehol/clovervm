#ifndef CL_SLAB_BITMAP_H
#define CL_SLAB_BITMAP_H

#include "memory/heap_constants.h"
#include "object_model/value_tags.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cl
{
    class SlabBitmap
    {
    public:
        static constexpr size_t WordBits = 64;
        static constexpr size_t WordCount =
            (DefaultSlabSize / value_ptr_granularity + WordBits - 1) / WordBits;

        bool test(size_t bit) const
        {
            return (words_[bit / WordBits] & mask(bit)) != 0;
        }

        void set(size_t bit) { words_[bit / WordBits] |= mask(bit); }
        void clear(size_t bit) { words_[bit / WordBits] &= ~mask(bit); }

        std::span<uint64_t, WordCount> words() { return words_; }
        std::span<const uint64_t, WordCount> words() const { return words_; }

    private:
        static constexpr uint64_t mask(size_t bit)
        {
            return uint64_t{1} << (bit % WordBits);
        }

        // Value-initialize to clear the words. Bump-only slabs leave them
        // alone.
        std::array<uint64_t, WordCount> words_;
    };
}  // namespace cl

#endif  // CL_SLAB_BITMAP_H
