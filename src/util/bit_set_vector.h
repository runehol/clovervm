#ifndef CL_UTIL_BIT_SET_VECTOR_H
#define CL_UTIL_BIT_SET_VECTOR_H

#include "runtime/fatal.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cl
{
    // A borrowed row. Copying a view aliases its bits. Use copy_from to
    // copy the bits into a different row.
    class BitSetView
    {
    public:
        bool test(size_t bit) const
        {
            assert(bit < bit_count_);
            return (words_[bit / WordBits] & mask(bit)) != 0;
        }

        void set(size_t bit)
        {
            assert(bit < bit_count_);
            words_[bit / WordBits] |= mask(bit);
        }

        void clear(size_t bit)
        {
            assert(bit < bit_count_);
            words_[bit / WordBits] &= ~mask(bit);
        }

        void clear_all() { std::ranges::fill(words_, uint64_t{0}); }

        void copy_from(BitSetView other)
        {
            assert(bit_count_ == other.bit_count_);
            for(size_t i = 0; i < words_.size(); ++i)
                words_[i] = other.words_[i];
        }

        BitSetView &operator|=(BitSetView other)
        {
            assert(bit_count_ == other.bit_count_);
            for(size_t i = 0; i < words_.size(); ++i)
                words_[i] |= other.words_[i];
            return *this;
        }

        BitSetView &operator&=(BitSetView other)
        {
            assert(bit_count_ == other.bit_count_);
            for(size_t i = 0; i < words_.size(); ++i)
                words_[i] &= other.words_[i];
            return *this;
        }

        void subtract(BitSetView other)
        {
            assert(bit_count_ == other.bit_count_);
            for(size_t i = 0; i < words_.size(); ++i)
                words_[i] &= ~other.words_[i];
        }

        bool operator==(BitSetView other) const
        {
            return bit_count_ == other.bit_count_ &&
                   std::ranges::equal(words_, other.words_);
        }

    private:
        friend class BitSetVector;
        static constexpr size_t WordBits = 64;
        static constexpr uint64_t mask(size_t bit)
        {
            return uint64_t{1} << (bit % WordBits);
        }

        BitSetView(std::span<uint64_t> words, size_t bit_count)
            : words_(words), bit_count_(bit_count)
        {
        }

        std::span<uint64_t> words_;
        size_t bit_count_;
    };

    // Each set starts on a word boundary. Padding bits start at zero and
    // stay zero under all supported operations.
    class BitSetVector
    {
    public:
        BitSetVector(size_t count, size_t bits_per_set)
            : count_(count), bits_per_set_(bits_per_set),
              words_per_set_(bits_per_set / BitSetView::WordBits +
                             (bits_per_set % BitSetView::WordBits != 0))
        {
            if(words_per_set_ != 0 &&
               count_ > words_.max_size() / words_per_set_)
                fatal("BitSetVector dimensions exceed maximum storage");
            words_.resize(count_ * words_per_set_);
        }

        BitSetView operator[](size_t index) &
        {
            assert(index < count_);
            return BitSetView(std::span<uint64_t>(words_).subspan(
                                  index * words_per_set_, words_per_set_),
                              bits_per_set_);
        }

        bool test(size_t index, size_t bit) const
        {
            assert(index < count_);
            assert(bit < bits_per_set_);
            size_t word = index * words_per_set_ + bit / BitSetView::WordBits;
            return (words_[word] & BitSetView::mask(bit)) != 0;
        }

    private:
        size_t count_;
        size_t bits_per_set_;
        size_t words_per_set_;
        std::vector<uint64_t> words_;
    };
}  // namespace cl

#endif  // CL_UTIL_BIT_SET_VECTOR_H
