#include "util/bit_set_vector.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <limits>

namespace cl
{
    TEST(BitSetVector, RowsAreIndependentAcrossWordBoundaries)
    {
        for(size_t width: {1u, 63u, 64u, 65u, 128u, 129u})
        {
            SCOPED_TRACE(width);
            BitSetVector sets(3, width);
            const BitSetVector &read_only = sets;
            BitSetView middle = sets[1];
            for(size_t bit = 0; bit < width; ++bit)
            {
                EXPECT_FALSE(middle.test(bit));
                middle.set(bit);
                EXPECT_TRUE(read_only.test(1, bit));
                EXPECT_FALSE(read_only.test(0, bit));
                EXPECT_FALSE(read_only.test(2, bit));
            }
            for(size_t bit = 0; bit < width; ++bit)
            {
                EXPECT_TRUE(sets[1].test(bit));
                sets[1].clear(bit);
                EXPECT_FALSE(middle.test(bit));
            }
            EXPECT_EQ(sets[0], middle);
        }
    }

    TEST(BitSetVector, ViewsAliasButCopyFromCopiesAllWords)
    {
        BitSetVector sets(2, 130);
        BitSetView first = sets[0];
        BitSetView alias = first;
        alias.set(63);
        first.set(64);
        first.set(129);
        sets[1].set(0);
        sets[1].copy_from(first);
        EXPECT_EQ(sets[1], first);
        alias.clear_all();
        EXPECT_NE(sets[1], first);
        for(size_t bit = 0; bit < 130; ++bit)
        {
            EXPECT_FALSE(first.test(bit));
            EXPECT_EQ(sets.test(1, bit), bit == 63 || bit == 64 || bit == 129);
        }
    }

    TEST(BitSetVector, UnionAndIntersectionAcrossVectors)
    {
        BitSetVector left(1, 129);
        BitSetVector right(1, 129);
        for(size_t bit = 0; bit < 129; ++bit)
        {
            if(bit % 2 == 0)
                left[0].set(bit);
            if(bit % 3 == 0)
                right[0].set(bit);
        }
        BitSetVector result(2, 129);
        result[0].copy_from(left[0]);
        result[1].copy_from(left[0]);
        result[0] |= right[0];
        result[1] &= right[0];
        for(size_t bit = 0; bit < 129; ++bit)
        {
            EXPECT_EQ(result.test(0, bit), bit % 2 == 0 || bit % 3 == 0);
            EXPECT_EQ(result.test(1, bit), bit % 6 == 0);
        }
    }

    TEST(BitSetVector, SubtractRemovesOnlyCommonBits)
    {
        BitSetVector sets(2, 129);
        sets[0].set(63);
        sets[0].set(64);
        sets[0].set(128);
        sets[1].set(0);
        sets[1].set(63);
        sets[1].set(128);
        sets[0].subtract(sets[1]);
        EXPECT_FALSE(sets.test(0, 0));
        EXPECT_FALSE(sets.test(0, 63));
        EXPECT_TRUE(sets.test(0, 64));
        EXPECT_FALSE(sets.test(0, 128));
        EXPECT_TRUE(sets.test(1, 63));
        sets[0].subtract(sets[0]);
        EXPECT_FALSE(sets.test(0, 64));
    }

    TEST(BitSetVector, ZeroWidthRows)
    {
        BitSetVector sets(2, 0);
        sets[0].clear_all();
        sets[0].copy_from(sets[1]);
        sets[0] |= sets[1];
        sets[0] &= sets[1];
        sets[0].subtract(sets[1]);
        EXPECT_EQ(sets[0], sets[1]);
    }

    TEST(BitSetVector, EqualityIncludesLogicalWidth)
    {
        BitSetVector narrow(1, 65);
        BitSetVector wide(1, 66);
        EXPECT_NE(narrow[0], wide[0]);
    }

#ifndef NDEBUG
    TEST(BitSetVector, RejectsPaddingBitsAndMismatchedWidths)
    {
        BitSetVector narrow(1, 65);
        BitSetVector wide(1, 66);
        EXPECT_DEATH(narrow[0].set(65), "bit < bit_count_");
        EXPECT_DEATH(narrow[0] |= wide[0], "bit_count_ == other.bit_count_");
        EXPECT_DEATH(narrow[0].subtract(wide[0]),
                     "bit_count_ == other.bit_count_");
    }
#endif

    TEST(BitSetVector, RejectsOverflowingDimensions)
    {
        EXPECT_DEATH(
            BitSetVector(std::numeric_limits<size_t>::max() / 2 + 1, 65),
            "BitSetVector dimensions");
    }
}  // namespace cl
