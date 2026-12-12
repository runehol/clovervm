#include "gc/stable_spaces.h"

#include "gc_stable_destination.h"
#include "memory/bump_heap.h"
#include "memory/slab_pool.h"
#include "object_model/value_tags.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

using namespace cl;
using namespace cl::gc;

namespace
{
    SlabBitmap *scratch_for(const char *slot)
    {
        return StableSpaces::free_bitmap(*SlabAllocator::from_object(slot));
    }
}  // namespace

TEST(GCStableSpaces, SelectsExistingSlabsAcrossHeaps)
{
    SlabPool pool;
    StableHeap first(pool);
    StableHeap second(pool);
    StableHeap outside(pool);
    auto retire_first = test::retire_stable_on_exit(first);
    auto retire_second = test::retire_stable_on_exit(second);
    auto retire_outside = test::retire_stable_on_exit(outside);
    BumpHeap moving(pool, value_refcounted_ptr_tag);
    BumpHeap immortal(pool, value_interned_ptr_tag);
    char *small = first.allocate(32);
    char *medium = first.allocate(64);
    char *oversized = second.allocate(DefaultSlabSize + 1);
    char *unselected = outside.allocate(32);
    char *movable = moving.allocate(32);
    char *permanent = immortal.allocate(32);

    {
        StableSpaces empty({});
        EXPECT_EQ(nullptr, scratch_for(small));
    }

    std::array heaps{&first, &second};
    {
        StableSpaces spaces(heaps);
        SlabBitmap *bits = scratch_for(small);
        ASSERT_NE(nullptr, bits);
        ASSERT_NE(nullptr, scratch_for(medium));
        ASSERT_NE(nullptr, scratch_for(oversized));
        EXPECT_EQ(nullptr, scratch_for(unselected));
        EXPECT_EQ(nullptr, scratch_for(movable));
        EXPECT_EQ(nullptr, scratch_for(permanent));

        // The scratch bitmap starts all-free, even for installed objects.
        // A dedicated slab has just one valid bit.
        EXPECT_TRUE(bits->test(0));
        EXPECT_EQ(1u, scratch_for(oversized)->words()[0]);
        EXPECT_EQ(0u, scratch_for(oversized)->words()[1]);
        bits->clear(0);
        bits->clear(1);
        EXPECT_TRUE(scratch_for(medium)->test(0));
        EXPECT_TRUE(scratch_for(oversized)->test(0));
        EXPECT_EQ(small + 32, first.allocate(32));
        EXPECT_EQ(bits, scratch_for(small + 32));
    }
    for(char *slot: {small, medium, oversized})
    {
        EXPECT_EQ(nullptr, scratch_for(slot));
    }
    EXPECT_EQ(small + 64, first.allocate(32));
}

TEST(GCStableSpaces, GrowthParticipatesOnlyInNextCollection)
{
    SlabPool pool;
    StableHeap heap(pool);
    auto retire = test::retire_stable_on_exit(heap);
    std::array heaps{&heap};
    constexpr size_t stride = 16 * 1024;
    constexpr size_t count =
        (DefaultSlabSize - value_refcounted_ptr_tag) / stride;
    char *first = heap.allocate(stride);
    for(size_t i = 1; i < count; ++i)
    {
        ASSERT_EQ(first + i * stride, heap.allocate(stride));
    }
    char *fresh;
    char *oversized;
    {
        StableSpaces spaces(heaps);
        SlabBitmap *bits = scratch_for(first);
        ASSERT_NE(nullptr, bits);
        EXPECT_EQ((uint64_t{1} << count) - 1, bits->words()[0]);
        bits->clear(0);
        fresh = heap.allocate(stride);
        oversized = heap.allocate(DefaultSlabSize + 1);
        ASSERT_NE(SlabAllocator::from_object(first),
                  SlabAllocator::from_object(fresh));
        EXPECT_EQ(nullptr, scratch_for(fresh));
        EXPECT_EQ(nullptr, scratch_for(oversized));
        EXPECT_EQ(bits, scratch_for(first));
        EXPECT_FALSE(bits->test(0));
    }
    {
        StableSpaces next(heaps);
        for(char *slot: {first, fresh, oversized})
        {
            ASSERT_NE(nullptr, scratch_for(slot));
            EXPECT_TRUE(scratch_for(slot)->test(0));
        }
    }
    heap.visit_slabs([](const SlabAllocator &slab) {
        EXPECT_EQ(nullptr, slab.get_collection_data());
    });
}

#ifndef NDEBUG
TEST(GCStableSpacesDeathTest, RejectsInvalidAttachmentLifetime)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    SlabBitmap bits{};
    EXPECT_DEATH(slab->detach_collection_data(), "collection_data != nullptr");
    EXPECT_DEATH(slab->attach_collection_data(nullptr), "data != nullptr");
    slab->attach_collection_data(&bits);
    EXPECT_DEATH(slab->attach_collection_data(&bits),
                 "collection_data == nullptr");
    EXPECT_DEATH(pool.return_empty_slab(slab), "get_collection_data");
    slab->detach_collection_data();
    pool.return_empty_slab(slab);
}
#endif
