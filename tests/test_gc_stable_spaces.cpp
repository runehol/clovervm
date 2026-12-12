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
    bool participates(const char *slot)
    {
        return SlabAllocator::from_object(slot)
            ->is_participating_in_collection();
    }

    SlabBitmap &scratch_for(const char *slot)
    {
        return SlabAllocator::from_object(slot)->stable_scratch_bitmap();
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
        EXPECT_FALSE(participates(small));
    }

    std::array heaps{&first, &second};
    {
        StableSpaces spaces(heaps);
        ASSERT_TRUE(participates(small));
        auto &bits = scratch_for(small);
        ASSERT_TRUE(participates(medium));
        ASSERT_TRUE(participates(oversized));
        EXPECT_FALSE(participates(unselected));
        EXPECT_FALSE(participates(movable));
        EXPECT_FALSE(participates(permanent));

        // The scratch bitmap starts all-free, even for installed objects.
        // A dedicated slab has just one valid bit.
        EXPECT_TRUE(bits.test(0));
        auto &large_bits = scratch_for(oversized);
        EXPECT_EQ(1u, large_bits.words()[0]);
        EXPECT_EQ(0u, large_bits.words()[1]);
        bits.clear(0);
        bits.clear(1);
        EXPECT_TRUE(scratch_for(medium).test(0));
        EXPECT_TRUE(large_bits.test(0));
        EXPECT_EQ(small + 32, first.allocate(32));
        EXPECT_EQ(&bits, &scratch_for(small + 32));
    }
    for(char *slot: {small, medium, oversized})
    {
        EXPECT_FALSE(participates(slot));
    }
    EXPECT_EQ(small + 64, first.allocate(32));
}

TEST(GCStableSpaces, RetiresAcrossHeapsBeforePublishingAnySlab)
{
    SlabPool pool;
    StableHeap first(pool);
    StableHeap second(pool);
    auto retire_first = test::retire_stable_on_exit(first);
    auto retire_second = test::retire_stable_on_exit(second);
    char *dead = first.allocate(32);
    char *live = first.allocate(32);
    char *oversized = second.allocate(DefaultSlabSize + 1);
    std::array heaps{&first, &second};
    StableSpaces spaces(heaps);
    EXPECT_TRUE(SlabAllocator::from_object(live)->stable_try_mark(live));
    size_t retired = 0;
    spaces.sweep([&](char *slot) {
        EXPECT_TRUE(participates(live));
        EXPECT_TRUE(participates(oversized));
        EXPECT_TRUE(slot == dead || slot == oversized);
        ++retired;
    });
    EXPECT_EQ(2u, retired);
    EXPECT_FALSE(participates(live));
    EXPECT_EQ(dead, first.allocate(32));
    second.visit_slabs([](const SlabAllocator &) {
        ADD_FAILURE() << "retained oversized slab";
    });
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
        ASSERT_TRUE(participates(first));
        auto &bits = scratch_for(first);
        EXPECT_EQ((uint64_t{1} << count) - 1, bits.words()[0]);
        bits.clear(0);
        fresh = heap.allocate(stride);
        oversized = heap.allocate(DefaultSlabSize + 1);
        ASSERT_NE(SlabAllocator::from_object(first),
                  SlabAllocator::from_object(fresh));
        EXPECT_FALSE(participates(fresh));
        EXPECT_FALSE(participates(oversized));
        EXPECT_TRUE(participates(first));
        EXPECT_FALSE(bits.test(0));
    }
    {
        StableSpaces next(heaps);
        for(char *slot: {first, fresh, oversized})
        {
            ASSERT_TRUE(participates(slot));
            EXPECT_TRUE(scratch_for(slot).test(0));
        }
    }
    heap.visit_slabs([](const SlabAllocator &slab) {
        EXPECT_FALSE(slab.is_participating_in_collection());
    });
}

TEST(GCStableSpaces, RecycledSlabStartsOutsideCollection)
{
    SlabPool pool;
    StableHeap heap(pool);
    auto retire = test::retire_stable_on_exit(heap);
    std::array heaps{&heap};
    SlabAllocator *slab = pool.acquire_slab();
    EXPECT_FALSE(slab->is_participating_in_collection());
    slab->initialize(SlabMode::Stable, value_refcounted_ptr_tag, 32);
    slab->stable_begin_collection();
    slab->stable_scratch_bitmap().clear(0);
    slab->stable_end_collection();
    slab->stable_deinitialize();
    pool.return_empty_slab(slab);

    {
        StableSpaces spaces(heaps);
        char *slot = heap.allocate(64);
        ASSERT_EQ(slab, SlabAllocator::from_object(slot));
        EXPECT_FALSE(participates(slot));
    }
    StableSpaces next(heaps);
    ASSERT_TRUE(slab->is_participating_in_collection());
    EXPECT_TRUE(slab->stable_scratch_bitmap().test(0));
}

#ifndef NDEBUG
TEST(GCStableSpacesDeathTest, RejectsInvalidParticipation)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    EXPECT_DEATH(slab->stable_begin_collection(), "SlabMode::Stable");
    slab->initialize(SlabMode::Stable, value_refcounted_ptr_tag, 32);
    EXPECT_DEATH(slab->stable_end_collection(), "participating_in_collection");
    EXPECT_DEATH(slab->stable_scratch_bitmap(), "participating_in_collection");
    slab->stable_begin_collection();
    EXPECT_DEATH(slab->stable_begin_collection(),
                 "!participating_in_collection");
    EXPECT_DEATH(slab->stable_deinitialize(), "!participating_in_collection");
    EXPECT_DEATH(pool.return_empty_slab(slab),
                 "is_participating_in_collection");
    slab->stable_end_collection();
    slab->stable_deinitialize();
    pool.return_empty_slab(slab);
}
#endif
