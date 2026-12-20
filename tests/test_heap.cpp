#include "builtin_types/tuple.h"
#include "gc_test_helpers.h"
#include "memory/allocation_pressure.h"
#include "memory/bump_heap.h"
#include "memory/heap_constants.h"
#include "memory/root.h"
#include "memory/safepoint_requests.h"
#include "memory/slab_bitmap.h"
#include "memory/stable_heap.h"
#include "memory/stable_size_class.h"
#include "object_model/validity_cell.h"
#include "platform/virtual_memory.h"
#include "test_helpers.h"

#include <absl/cleanup/cleanup.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

using namespace cl;

namespace
{

    class ReentrantImmortalObject : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::TestOnly;
        CL_DECLARE_STATIC_OBJECT_SIZE(ReentrantImmortalObject);

        explicit ReentrantImmortalObject(VirtualMachine &vm)
            : HeapObject(native_layout),
              nested(vm.make_immortal_internal_raw<ValidityCell>(
                  ValidityCellDependencyMutability::Mutable))
        {
        }

        ValidityCell *nested;
    };

    SlabAllocator *find_bump_slab(BumpHeap &heap, const char *memory)
    {
        uintptr_t address = reinterpret_cast<uintptr_t>(memory);
        SlabAllocator *result = nullptr;
        heap.visit_slabs([&](SlabAllocator &slab) {
            if(reinterpret_cast<uintptr_t>(slab.start()) <= address &&
               address < reinterpret_cast<uintptr_t>(slab.end()))
            {
                result = &slab;
            }
        });
        return result;
    }

    class StableHeapTest : public ::testing::Test
    {
    protected:
        ~StableHeapTest() override
        {
            heap.visit_mutable_slabs(
                [](SlabAllocator &slab) { slab.stable_begin_collection(); });
            heap.apply_sweep();
        }

        size_t slab_count() const
        {
            size_t count = 0;
            heap.visit_slabs([&](const SlabAllocator &) { ++count; });
            return count;
        }

        const SlabAllocator *find_slab(const char *slot) const
        {
            const SlabAllocator *result = nullptr;
            uintptr_t address = reinterpret_cast<uintptr_t>(slot);
            heap.visit_slabs([&](const SlabAllocator &slab) {
                if(reinterpret_cast<uintptr_t>(slab.start()) <= address &&
                   address < reinterpret_cast<uintptr_t>(slab.end()))
                {
                    result = &slab;
                }
            });
            return result;
        }

        SlabPool pool;
        SafepointRequests requests;
        AllocationPressure pressure{requests};
        StableHeap heap{pool, &pressure};
    };

}  // namespace

TEST(SlabBitmap, AssignmentCopiesIndependentBitsAcrossWords)
{
    constexpr size_t last_first_word = SlabBitmap::WordBits - 1;
    constexpr size_t first_second_word = SlabBitmap::WordBits;
    constexpr size_t last_bit =
        SlabBitmap::WordCount * SlabBitmap::WordBits - 1;
    SlabBitmap source{};
    EXPECT_FALSE(source.test(last_first_word));
    EXPECT_FALSE(source.test(first_second_word));
    EXPECT_FALSE(source.test(last_bit));
    source.set(last_first_word);
    source.set(first_second_word);

    SlabBitmap copy{};
    copy.set(last_bit);
    copy = source;
    EXPECT_TRUE(copy.test(last_first_word));
    EXPECT_TRUE(copy.test(first_second_word));
    EXPECT_FALSE(copy.test(last_bit));

    copy.clear(last_first_word);
    source.clear(first_second_word);
    EXPECT_TRUE(source.test(last_first_word));
    EXPECT_TRUE(copy.test(first_second_word));
}

TEST(VirtualMemory, ReturnsNullOnAllocationFailure)
{
    EXPECT_EQ(nullptr, platform::allocate_virtual_memory(0, DefaultSlabSize));
    EXPECT_EQ(nullptr,
              platform::allocate_virtual_memory(SIZE_MAX, DefaultSlabSize));
    constexpr size_t impossible = SIZE_MAX / 2;
    EXPECT_EQ(nullptr,
              platform::allocate_virtual_memory(impossible, DefaultSlabSize));
}

TEST(SlabAllocator, AlignsMappingBasesAndPreservesLogicalSizes)
{
    SlabAllocator small(96);
    SlabAllocator ordinary(DefaultSlabSize);
    SlabAllocator oversized(DefaultSlabSize + 17);
    SlabAllocator large(3 * DefaultSlabSize + SlabLookupGranuleSize);
    auto check = [](SlabAllocator &slab, size_t size) {
        EXPECT_EQ(0u,
                  reinterpret_cast<uintptr_t>(slab.start()) % DefaultSlabSize);
        EXPECT_EQ(size, slab.size());
        EXPECT_EQ(slab.start() + size, slab.end());
        slab.start()[sizeof(SlabAllocator *)] = 1;
        slab.start()[size - 1] = 2;
    };
    check(small, 96);
    check(ordinary, DefaultSlabSize);
    check(oversized, DefaultSlabSize + 17);
    check(large, 3 * DefaultSlabSize + SlabLookupGranuleSize);
    for(auto *slab: {&small, &ordinary, &oversized, &large})
    {
        EXPECT_EQ(1, slab->start()[sizeof(SlabAllocator *)]);
        EXPECT_EQ(2, slab->end()[-1]);
    }
}

TEST(SlabAllocator, BackpointerFindsOwnerThroughLastOrdinarySlot)
{
    SlabPool pool;
    BumpHeap heap(pool, value_collectible_ptr_tag);
    char *first = heap.allocate(value_ptr_granularity);
    auto *slab = find_bump_slab(heap, first);
    ASSERT_NE(nullptr, slab);
    EXPECT_EQ(slab, SlabAllocator::from_object(first));
    constexpr size_t slots =
        (DefaultSlabSize - value_collectible_ptr_tag) / value_ptr_granularity;
    for(size_t i = 1; i < slots; ++i)
    {
        char *slot = heap.allocate(value_ptr_granularity);
        ASSERT_EQ(first + i * value_ptr_granularity, slot);
        EXPECT_EQ(slab, SlabAllocator::from_object(slot));
    }
    EXPECT_NE(slab,
              SlabAllocator::from_object(heap.allocate(value_ptr_granularity)));
    EXPECT_EQ(slab, SlabAllocator::from_object(first));
}

TEST(SlabAllocator, BumpPreservesTagAndCursorOnFailedAllocation)
{
    for(size_t offset: {value_collectible_ptr_tag, value_immortal_ptr_tag})
    {
        SlabAllocator slab(3 * value_ptr_granularity);
        slab.initialize(SlabMode::Bump, offset);
        EXPECT_EQ(0u, slab.bump_bytes_reserved());
        EXPECT_EQ(slab.start() + offset, slab.bump_allocate(1));
        EXPECT_EQ(nullptr, slab.bump_allocate(SIZE_MAX));
        EXPECT_EQ(value_ptr_granularity, slab.bump_bytes_reserved());
        EXPECT_EQ(slab.start() + offset + value_ptr_granularity,
                  slab.bump_allocate(value_ptr_granularity));
        EXPECT_EQ(nullptr, slab.bump_allocate(1));
        EXPECT_EQ(2 * value_ptr_granularity, slab.bump_bytes_reserved());
    }
}

TEST(SlabAllocator, StableSlotsReuseHolesAcrossBitmapWords)
{
    constexpr size_t stride = 64;
    constexpr size_t offset = value_collectible_ptr_tag;
    for(size_t slot_count: {64u, 65u})
    {
        SlabAllocator slab(offset + slot_count * stride);
        slab.initialize(SlabMode::Stable, offset, stride);

        std::vector<char *> slots;
        for(size_t i = 0; i < slot_count; ++i)
        {
            char *slot = slab.stable_allocate();
            ASSERT_EQ(slab.start() + offset + i * stride, slot);
            EXPECT_EQ(offset, reinterpret_cast<uintptr_t>(slot) %
                                  value_ptr_granularity);
            slots.push_back(slot);
        }
        EXPECT_EQ(nullptr, slab.stable_allocate());
        EXPECT_EQ(nullptr, slab.stable_allocate());

        char *survivor = slots[1];
        survivor[0] = 'a';
        survivor[stride - 1] = 'z';
        slots.front()[0] = 'x';
        slab.stable_release_slot(slots.front());
        slab.stable_release_slot(slots.back());
        EXPECT_EQ('x', slots.front()[0]);
        ASSERT_EQ(slots.front(), slab.stable_allocate());
        ASSERT_EQ(slots.back(), slab.stable_allocate());
        EXPECT_EQ(nullptr, slab.stable_allocate());
        EXPECT_EQ('a', survivor[0]);
        EXPECT_EQ('z', survivor[stride - 1]);

        for(char *slot: slots)
        {
            slab.stable_release_slot(slot);
        }
        slab.stable_deinitialize();
        EXPECT_FALSE(slab.is_initialized());
    }
}

TEST(SlabAllocator, EnumeratesDeadSlotsWithoutPublishingSweep)
{
    constexpr size_t count = SlabBitmap::WordBits + 2;
    constexpr size_t stride = 96;
    SlabAllocator slab(value_collectible_ptr_tag + count * stride);
    slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, stride);
    slab.stable_begin_collection();
    auto dead_slots = [&] {
        std::vector<char *> result;
        slab.stable_for_each_dead_slot(
            [&](char *slot) { result.push_back(slot); });
        return result;
    };
    EXPECT_TRUE(dead_slots().empty());

    std::vector<char *> slots;
    for(size_t i = 0; i < count; ++i)
    {
        slots.push_back(slab.stable_allocate());
    }
    EXPECT_EQ(slots, dead_slots());
    for(char *slot: slots)
    {
        EXPECT_TRUE(slab.stable_try_mark(slot));
        EXPECT_FALSE(slab.stable_try_mark(slot));
        EXPECT_TRUE(slab.stable_is_marked(slot));
    }
    EXPECT_TRUE(dead_slots().empty());
    EXPECT_EQ(StableSlabOccupancy::Full, slab.stable_apply_sweep().occupancy);

    // Leave a hole and a slot that a copy will occupy during tracing.
    slab.stable_release_slot(slots[1]);
    slab.stable_release_slot(slots[2]);
    slab.stable_begin_collection();
    for(size_t i = 3; i < count; ++i)
    {
        if(i != 63 && i != 64)
        {
            EXPECT_TRUE(slab.stable_try_mark(slots[i]));
        }
    }
    ASSERT_EQ(slots[1], slab.stable_allocate());
    EXPECT_TRUE(slab.stable_try_mark(slots[1]));
    const auto &completed = slab.stable_scratch_bitmap();
    const SlabBitmap before = completed;
    const std::vector<char *> expected{slots[0], slots[63], slots[64]};
    EXPECT_EQ(expected, dead_slots());
    EXPECT_EQ(expected, dead_slots());
    EXPECT_TRUE(std::ranges::equal(before.words(), completed.words()));
    EXPECT_EQ(slots[2], slab.stable_allocate());
    EXPECT_EQ(nullptr, slab.stable_allocate());

    slab.stable_end_collection();
    slab.stable_begin_collection();
    slab.stable_apply_sweep();
    slab.stable_deinitialize();
}

TEST(StableSizeClass, SweepReusesOlderSlabAndReturnsEmptySlabs)
{
    constexpr size_t stride = 64;
    constexpr size_t slots_per_slab = SlabBitmap::WordBits + 1;
    SlabPool pool(value_collectible_ptr_tag + slots_per_slab * stride);
    StableSizeClass size_class(pool, stride);
    auto retire_all = [&] {
        size_class.visit_mutable_slabs(
            [](SlabAllocator &slab) { slab.stable_begin_collection(); });
        size_class.apply_sweep();
    };
    absl::Cleanup cleanup = retire_all;
    auto collect_slabs = [&] {
        std::vector<const SlabAllocator *> slabs;
        size_class.visit_slabs(
            [&](const SlabAllocator &slab) { slabs.push_back(&slab); });
        return slabs;
    };
    EXPECT_TRUE(collect_slabs().empty());

    char *hole = size_class.allocate();
    char *survivor = size_class.allocate();
    char *next_hole = size_class.allocate();
    ASSERT_NE(nullptr, survivor);
    survivor[0] = 'a';
    survivor[stride - 1] = 'z';
    for(size_t index = 3; index < slots_per_slab; ++index)
    {
        (void)size_class.allocate();
    }
    auto slabs = collect_slabs();
    ASSERT_EQ(1u, slabs.size());
    const SlabAllocator *older = slabs.front();
    EXPECT_EQ(older->start() + value_collectible_ptr_tag, hole);
    for(size_t index = 0; index < slots_per_slab; ++index)
    {
        (void)size_class.allocate();
    }
    ASSERT_EQ(2u, collect_slabs().size());

    size_class.visit_mutable_slabs([&](SlabAllocator &slab) {
        slab.stable_begin_collection();
        if(&slab == older)
        {
            EXPECT_TRUE(slab.stable_try_mark(survivor));
        }
        else
        {
            for(size_t i = 0; i < slots_per_slab; ++i)
            {
                EXPECT_TRUE(slab.stable_try_mark(
                    slab.start() + value_collectible_ptr_tag + i * stride));
            }
        }
    });
    size_class.apply_sweep();
    EXPECT_EQ(hole, size_class.allocate());
    EXPECT_EQ(next_hole, size_class.allocate());
    EXPECT_EQ(2u, collect_slabs().size());
    EXPECT_EQ('a', survivor[0]);
    EXPECT_EQ('z', survivor[stride - 1]);

    retire_all();
    EXPECT_TRUE(collect_slabs().empty());
    ASSERT_EQ(2u, pool.empty_slab_cache_size_for_testing());

    (void)size_class.allocate();
    ASSERT_EQ(1u, collect_slabs().size());
    EXPECT_EQ(1u, pool.empty_slab_cache_size_for_testing());
}

TEST(AllocationPressure, RequestsOncePerBudgetCrossing)
{
    SafepointRequests requests;
    AllocationPressure pressure(requests, 100);
    pressure.account(99);
    EXPECT_FALSE(pressure.over_budget());
    EXPECT_FALSE(requests.pending());
    pressure.account(1);
    EXPECT_TRUE(pressure.over_budget());
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.account(100);
    EXPECT_FALSE(requests.pending());
    pressure.reset();
    pressure.account(101);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.set_budget(0);
    pressure.account(100);
    EXPECT_FALSE(pressure.over_budget());
    EXPECT_FALSE(requests.pending());
}

TEST(AllocationPressure, ConcurrentChargesShareOneBudget)
{
    constexpr size_t workers = 4;
    constexpr size_t charges = 4096;
    SafepointRequests requests;
    AllocationPressure pressure(requests,
                                workers * charges * DefaultSlabSize + 1);
    std::array<std::thread, workers> threads;
    for(auto &thread: threads)
    {
        thread = std::thread([&] {
            for(size_t i = 0; i < charges; ++i)
                pressure.account(DefaultSlabSize);
        });
    }
    for(auto &thread: threads)
        thread.join();

    EXPECT_FALSE(requests.pending());
    pressure.account(1);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST_F(StableHeapTest, ChargesAcquiredSlabsButNotReusedSlots)
{
    pressure.set_budget(2 * DefaultSlabSize);
    char *hole = heap.allocate(32);
    char *survivor = heap.allocate(32);
    EXPECT_FALSE(requests.pending());
    for(int i = 0; i < 2; ++i)
    {
        heap.visit_mutable_slabs(
            [](SlabAllocator &slab) { slab.stable_begin_collection(); });
        ASSERT_TRUE(
            SlabAllocator::from_object(survivor)->stable_try_mark(survivor));
        heap.apply_sweep();
        EXPECT_EQ(64u, heap.allocated_bytes());
        EXPECT_EQ(32u, heap.bytes_used());
    }
    pressure.reset();

    EXPECT_EQ(hole, heap.allocate(32));
    heap.allocate(64);
    EXPECT_FALSE(requests.pending());
    heap.allocate(128);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST_F(StableHeapTest, ChargesCachedSlabsAndRoundedOversizedMappings)
{
    heap.allocate(32);
    heap.visit_mutable_slabs(
        [](SlabAllocator &slab) { slab.stable_begin_collection(); });
    heap.apply_sweep();
    ASSERT_EQ(1u, pool.empty_slab_cache_size_for_testing());

    // The tag offset pushes a slab-sized request into the next granule.
    pressure.set_budget(2 * DefaultSlabSize + SlabLookupGranuleSize);
    heap.allocate(32);
    EXPECT_EQ(0u, pool.empty_slab_cache_size_for_testing());
    EXPECT_FALSE(requests.pending());
    heap.allocate(DefaultSlabSize);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST_F(StableHeapTest, SingleOversizedMappingCanExceedBudget)
{
    pressure.set_budget(DefaultSlabSize);
    heap.allocate(2 * DefaultSlabSize);
    EXPECT_TRUE(requests.pending());
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST_F(StableHeapTest, SelectsSmallestFittingRegularSizeClass)
{
    constexpr size_t max_stride = 16 * 1024;
    size_t expected_slabs = 0;
    size_t expected_bytes = 0;
    EXPECT_EQ(0u, slab_count());
    for(size_t stride = value_ptr_granularity; stride <= max_stride;
        stride *= 2)
    {
        SCOPED_TRACE(stride);
        size_t first_extent =
            stride == value_ptr_granularity ? 1 : stride / 2 + 1;
        char *first = heap.allocate(first_extent);
        const SlabAllocator *slab = find_slab(first);
        ASSERT_NE(nullptr, slab);
        EXPECT_EQ(DefaultSlabSize, slab->size());
        EXPECT_EQ(slab->start() + value_collectible_ptr_tag, first);
        EXPECT_EQ(first + stride, heap.allocate(stride - 1));
        EXPECT_EQ(first + 2 * stride, heap.allocate(stride));
        EXPECT_EQ(++expected_slabs, slab_count());
        expected_bytes += 3 * stride;
        EXPECT_EQ(expected_bytes, heap.allocated_bytes());
        EXPECT_EQ(expected_bytes, heap.bytes_used());
    }
}

TEST_F(StableHeapTest, SweepsRegularSlotsAndDedicatedOversizedSlabsTogether)
{
    char *small_hole = heap.allocate(32);
    char *small_survivor = heap.allocate(32);
    char *medium_hole = heap.allocate(48);
    char *medium_survivor = heap.allocate(64);
    constexpr size_t boundary = 16 * 1024 + 1;
    constexpr size_t larger_extent = DefaultSlabSize + 1;
    char *retired = heap.allocate(boundary);
    char *survivor = heap.allocate(larger_extent);
    constexpr size_t retained =
        32 + 64 + DefaultSlabSize + value_ptr_granularity;
    constexpr size_t allocated =
        retained + 32 + 64 + 16 * 1024 + value_ptr_granularity;
    EXPECT_EQ(allocated, heap.allocated_bytes());
    EXPECT_EQ(allocated, heap.bytes_used());
    auto *retired_slab = SlabAllocator::from_object(retired);
    auto *survivor_slab = SlabAllocator::from_object(survivor);
    ASSERT_NE(nullptr, retired_slab);
    ASSERT_NE(nullptr, survivor_slab);
    ASSERT_NE(retired_slab, survivor_slab);
    EXPECT_EQ(survivor_slab, find_slab(survivor));
    EXPECT_EQ(4u, slab_count());
    heap.visit_mutable_slabs(
        [](SlabAllocator &slab) { slab.stable_begin_collection(); });
    for(auto *slab: {retired_slab, survivor_slab})
    {
        const auto &free_slots = slab->stable_scratch_bitmap();
        EXPECT_EQ(1u, free_slots.words()[0]);
        for(size_t index = 1; index < free_slots.words().size(); ++index)
        {
            EXPECT_EQ(0u, free_slots.words()[index]);
        }
        EXPECT_EQ(0u, slab->size() % SlabLookupGranuleSize);
    }
    EXPECT_EQ(retired_slab->start() + value_collectible_ptr_tag, retired);
    EXPECT_EQ(survivor_slab->start() + value_collectible_ptr_tag, survivor);
    std::vector<char *> dead;
    auto collect = [&](char *slot) { dead.push_back(slot); };
    EXPECT_TRUE(survivor_slab->stable_try_mark(survivor));
    retired_slab->stable_for_each_dead_slot(collect);
    survivor_slab->stable_for_each_dead_slot(collect);
    EXPECT_EQ(std::vector<char *>{retired}, dead);
    ASSERT_GE(static_cast<size_t>(survivor_slab->end() - survivor),
              larger_extent);
    survivor[0] = 'a';
    survivor[larger_extent - 1] = 'z';

    for(char *slot: {small_survivor, medium_survivor})
    {
        EXPECT_TRUE(SlabAllocator::from_object(slot)->stable_try_mark(slot));
    }
    EXPECT_EQ(6u, pool.stable_allocated_slots_for_testing());
    heap.apply_sweep();
    EXPECT_EQ(3u, pool.stable_allocated_slots_for_testing());
    EXPECT_EQ(allocated, heap.allocated_bytes());
    EXPECT_EQ(retained, heap.bytes_used());
    EXPECT_EQ(3u, slab_count());
    ASSERT_EQ(survivor_slab, find_slab(survivor));
    EXPECT_EQ('a', survivor[0]);
    EXPECT_EQ('z', survivor[larger_extent - 1]);
    EXPECT_EQ(small_hole, heap.allocate(32));
    EXPECT_EQ(medium_hole, heap.allocate(64));
    EXPECT_EQ(3u, slab_count());
    EXPECT_EQ(allocated + 96, heap.allocated_bytes());
    EXPECT_EQ(retained + 96, heap.bytes_used());

    heap.visit_mutable_slabs(
        [](SlabAllocator &slab) { slab.stable_begin_collection(); });
    heap.apply_sweep();
    EXPECT_EQ(0u, pool.stable_allocated_slots_for_testing());
    EXPECT_EQ(0u, heap.bytes_used());
    EXPECT_EQ(allocated + 96, heap.allocated_bytes());
}

TEST(StableHeapDeathTest, RejectsOversizedAllocationRoundingOverflow)
{
    SlabPool pool;
    StableHeap heap(pool);
    EXPECT_DEATH((void)heap.allocate(SIZE_MAX),
                 "oversized stable allocation size overflow");
    constexpr size_t aligned = SIZE_MAX & ~(size_t{value_ptr_granularity} - 1);
    EXPECT_DEATH((void)heap.allocate(aligned),
                 "oversized stable allocation size overflow");
}

TEST(SlabAllocatorDeathTest, RejectsInvalidStableSweepBitmap)
{
#ifdef NDEBUG
    GTEST_SKIP() << "Sweep bitmap checks are assertions";
#endif
    constexpr size_t stride = 64;
    SlabAllocator slab(value_collectible_ptr_tag +
                       (SlabBitmap::WordBits + 1) * stride);
    slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, stride);
    slab.stable_begin_collection();
    auto &free_slots = slab.stable_scratch_bitmap();
    // Slot zero would be visited before a malformed second word if the
    // visitor started before the entire bitmap had been validated.
    char *first = slab.stable_allocate();
    auto unexpected = [](char *) { std::abort(); };
    auto expect_invalid = [&] {
        EXPECT_DEATH(slab.stable_for_each_dead_slot(unexpected),
                     "stable_sweep_is_valid");
        EXPECT_DEATH((void)slab.stable_apply_sweep(), "stable_sweep_is_valid");
    };
    free_slots.set(SlabBitmap::WordBits + 1);
    expect_invalid();
    free_slots.clear(SlabBitmap::WordBits + 1);
    free_slots.set(2 * SlabBitmap::WordBits);
    expect_invalid();
    free_slots.clear(2 * SlabBitmap::WordBits);
    free_slots.clear(SlabBitmap::WordBits);
    expect_invalid();
    slab.stable_end_collection();
    slab.stable_release_slot(first);
    slab.stable_deinitialize();
}

TEST(SlabPool, BumpHeapReusesReturnedSlabWithDifferentOffset)
{
    SlabPool pool;
    SlabAllocator *slab;

    {
        BumpHeap heap(pool, value_collectible_ptr_tag);
        char *first = heap.allocate(sizeof(HeapObject));
        slab = find_bump_slab(heap, first);
        ASSERT_NE(nullptr, slab);
        EXPECT_EQ(slab->start() + value_collectible_ptr_tag, first);
        EXPECT_TRUE(slab->is_initialized());
        EXPECT_EQ(slab, SlabAllocator::from_object(first));
    }

    ASSERT_EQ(1u, pool.empty_slab_cache_size_for_testing());
    EXPECT_FALSE(slab->is_initialized());
    EXPECT_FALSE(pool.contains_active_address_for_testing(slab->start()));

    BumpHeap immortal_heap(pool, value_immortal_ptr_tag);
    char *memory = immortal_heap.allocate(sizeof(HeapObject));
    ASSERT_EQ(slab, find_bump_slab(immortal_heap, memory));
    memory[0] = 1;
    EXPECT_EQ(slab, SlabAllocator::from_object(memory));
    EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(slab->start()) % DefaultSlabSize);
    EXPECT_EQ(0u, pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(slab->start() + value_immortal_ptr_tag, memory);
    EXPECT_TRUE(slab->is_initialized());
    EXPECT_TRUE(pool.contains_active_address_for_testing(memory));
}

TEST(SlabPool, ReinitializesReturnedBumpSlabAsStable)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    slab->initialize(SlabMode::Bump, value_immortal_ptr_tag);
    ASSERT_NE(nullptr, slab->bump_allocate(value_ptr_granularity));

    slab->bump_deinitialize();
    EXPECT_FALSE(slab->is_initialized());
    pool.return_empty_slab(slab);

    SlabAllocator *reused = pool.acquire_slab();
    ASSERT_EQ(slab, reused);
    reused->initialize(SlabMode::Stable, value_collectible_ptr_tag, 64);
    EXPECT_EQ(0u, pool.stable_allocated_slots_for_testing());
    char *slot = reused->stable_allocate();
    ASSERT_EQ(reused->start() + value_collectible_ptr_tag, slot);
    reused->stable_release_slot(slot);
    reused->stable_deinitialize();
    pool.return_empty_slab(reused);
}

TEST(SlabPool, ReinitializesReturnedStableSlabAsBump)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    slab->initialize(SlabMode::Stable, value_collectible_ptr_tag, 64);
    char *slot = slab->stable_allocate();
    ASSERT_NE(nullptr, slot);
    EXPECT_EQ(slab, SlabAllocator::from_object(slot));
    EXPECT_EQ(1u, pool.stable_allocated_slots_for_testing());
    slab->stable_release_slot(slot);
    slab->stable_deinitialize();
    pool.return_empty_slab(slab);

    SlabAllocator *reused = pool.acquire_slab();
    ASSERT_EQ(slab, reused);
    reused->initialize(SlabMode::Bump, value_immortal_ptr_tag);
    EXPECT_EQ(reused->start() + value_immortal_ptr_tag,
              reused->bump_allocate(value_ptr_granularity));
    reused->bump_deinitialize();
    pool.return_empty_slab(reused);
}

TEST(SlabPool, CountsStableSlotsAcrossWordsAndIgnoresOtherSlabs)
{
    SlabPool pool;
    BumpHeap bump(pool, value_immortal_ptr_tag);
    bump.allocate(32);
    auto *slab = pool.acquire_slab();
    slab->initialize(SlabMode::Stable, value_collectible_ptr_tag, 64);
    EXPECT_EQ(0u, pool.stable_allocated_slots_for_testing());
    std::array<char *, SlabBitmap::WordBits + 1> slots;
    for(auto &slot: slots)
    {
        slot = slab->stable_allocate();
        ASSERT_NE(nullptr, slot);
    }
    EXPECT_EQ(slots.size(), pool.stable_allocated_slots_for_testing());
    slab->stable_release_slot(slots.front());
    EXPECT_EQ(slots.size() - 1, pool.stable_allocated_slots_for_testing());
    EXPECT_EQ(slots.front(), slab->stable_allocate());
    EXPECT_EQ(slots.size(), pool.stable_allocated_slots_for_testing());
    for(char *slot: slots)
        slab->stable_release_slot(slot);
    slab->stable_deinitialize();
    pool.return_empty_slab(slab);
    EXPECT_EQ(0u, pool.stable_allocated_slots_for_testing());
}

TEST(SlabAllocatorDeathTest, RejectsInvalidStableLayouts)
{
    SlabAllocator slab(64);
    EXPECT_DEATH(slab.initialize(SlabMode::Stable, value_collectible_ptr_tag),
                 "invalid stable slab layout");
#ifndef NDEBUG
    EXPECT_DEATH(
        slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, 48),
        "stride % value_ptr_granularity == 0");
#endif
    EXPECT_DEATH(
        slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, 64),
        "stable slab slot count out of range");

    SlabAllocator too_large(DefaultSlabSize + value_collectible_ptr_tag +
                            value_ptr_granularity);
    EXPECT_DEATH(too_large.initialize(SlabMode::Stable,
                                      value_collectible_ptr_tag,
                                      value_ptr_granularity),
                 "stable slab slot count out of range");
}

TEST(SlabAllocatorDeathTest, ReportsMappingFailure)
{
    EXPECT_DEATH((void)SlabAllocator(0), "failed to allocate slab");
}

TEST(SlabAllocatorDeathTest, RejectsUnrepresentableMappingBeforeAllocation)
{
    constexpr size_t huge =
        static_cast<size_t>(std::numeric_limits<ptrdiff_t>::max()) + 1;
    EXPECT_DEATH((void)SlabAllocator(huge), "slab mapping is too large");
}

#ifndef NDEBUG
TEST(SlabAllocatorDeathTest, RejectsOffsetOverlappingBackpointer)
{
    SlabAllocator slab(64);
    EXPECT_DEATH(slab.initialize(SlabMode::Bump, sizeof(SlabAllocator *) - 1),
                 "offset >= sizeof");
}

TEST(SlabAllocatorDeathTest, RejectsInvalidStableSlotRelease)
{
    constexpr size_t stride = 64;
    SlabAllocator slab(value_collectible_ptr_tag + stride);
    slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, stride);
    char *slot = slab.stable_allocate();
    ASSERT_NE(nullptr, slot);
    EXPECT_DEATH(slab.stable_release_slot(slot + 1), "delta % stable_stride");
    EXPECT_DEATH(slab.stable_release_slot(slab.end()),
                 "slot_index < stable_slot_count");
    EXPECT_DEATH(slab.stable_deinitialize(), "stable_last_word_mask");
    slab.stable_release_slot(slot);
    EXPECT_DEATH(slab.stable_release_slot(slot), "bitmap");
}

TEST(SlabAllocatorDeathTest, RejectsAllocationBeforeInitialization)
{
    SlabAllocator slab(64);
    EXPECT_DEATH(slab.bump_allocate(32), "SlabMode::Bump");
}

TEST(SlabAllocatorDeathTest, RejectsAllocationInWrongMode)
{
    SlabAllocator slab(64);
    slab.initialize(SlabMode::Bump, value_immortal_ptr_tag);
    EXPECT_DEATH(slab.stable_allocate(), "SlabMode::Stable");

    slab.bump_deinitialize();
    slab.initialize(SlabMode::Stable, value_collectible_ptr_tag, 32);
    EXPECT_DEATH(slab.bump_allocate(32), "SlabMode::Bump");
}

TEST(SlabPoolDeathTest, RejectsReturningInitializedSlab)
{
    SlabPool heap;
    SlabAllocator *slab = heap.acquire_slab();
    slab->initialize(SlabMode::Bump, value_collectible_ptr_tag);
    EXPECT_DEATH(heap.return_empty_slab(slab), "is_initialized");
    slab->bump_deinitialize();
    heap.return_empty_slab(slab);
}
#endif

TEST(SlabPool, VmCountsOnlyStableSlotsInSharedPool)
{
    test::VmTestContext context;
    auto &vm = context.vm();
    ThreadState::ActivationScope activation(context.thread());
    SlabPool &pool = vm.get_slab_pool();
    size_t slots_before = pool.stable_allocated_slots_for_testing();
    CodeObject *ordinary =
        test::make_stable_test_code(*context.thread()).extract();
    EXPECT_EQ(slots_before + 1, pool.stable_allocated_slots_for_testing());

    size_t immortal_before = vm.immortal_bytes_reserved_for_testing();
    auto *interned =
        vm.get_or_create_interned_string_raw(L"shared-slab-pool-test");
    auto *immortal = vm.make_immortal_object_raw<Tuple>(0);
    EXPECT_EQ(slots_before + 1, pool.stable_allocated_slots_for_testing());
    EXPECT_GT(vm.immortal_bytes_reserved_for_testing(), immortal_before);

    SlabAllocator *ordinary_slab = SlabAllocator::from_object(ordinary);
    ASSERT_NE(nullptr, ordinary_slab);
    EXPECT_TRUE(ordinary->is_non_moving());
    EXPECT_EQ(value_collectible_ptr_tag,
              reinterpret_cast<uintptr_t>(ordinary) % value_ptr_granularity);
    EXPECT_EQ(interned,
              vm.get_or_create_interned_string_raw(L"shared-slab-pool-test"));

    for(HeapObject *object: {static_cast<HeapObject *>(interned),
                             static_cast<HeapObject *>(immortal)})
    {
        EXPECT_NE(ordinary_slab, SlabAllocator::from_object(object));
        EXPECT_EQ(value_immortal_ptr_tag,
                  reinterpret_cast<uintptr_t>(object) % value_ptr_granularity);
        EXPECT_TRUE(object->is_non_moving());
        EXPECT_TRUE(heap_ptr_is_immortal(object));
    }
}

TEST(SlabPool, ImmortalConstructionCanAllocateAnImmortalObject)
{
    test::VmTestContext context;
    auto &vm = context.vm();
    ThreadState::ActivationScope activation(context.thread());
    auto *object = vm.make_immortal_internal_raw<ReentrantImmortalObject>(vm);
    ASSERT_NE(nullptr, object->nested);
    EXPECT_TRUE(heap_ptr_is_immortal(object));
    EXPECT_TRUE(heap_ptr_is_immortal(object->nested));
    EXPECT_TRUE(object->is_non_moving());
    EXPECT_TRUE(object->nested->is_non_moving());
}

TEST(SlabPool, InitialCacheUsesMinimumCapacityAndEvictsOldestSlab)
{
    constexpr size_t capacity = SlabPool::MinimumCacheCapacity;
    SlabPool pool;
    std::array<SlabAllocator *, capacity + 1> slabs;
    for(auto &slab: slabs)
        slab = pool.acquire_slab();

    for(size_t i = 0; i < capacity; ++i)
        pool.return_empty_slab(slabs[i]);
    ASSERT_EQ(capacity, pool.empty_slab_cache_size_for_testing());
    pool.return_empty_slab(slabs.back());
    ASSERT_EQ(capacity, pool.empty_slab_cache_size_for_testing());

    for(size_t i = capacity; i > 0; --i)
        EXPECT_EQ(slabs[i], pool.acquire_slab());
    EXPECT_EQ(0u, pool.empty_slab_cache_size_for_testing());
}

TEST(SlabPool, LowerTargetImmediatelyEvictsOldestCachedSlabs)
{
    constexpr size_t floor = SlabPool::MinimumCacheCapacity;
    SlabPool pool(SlabLookupGranuleSize);
    std::array<SlabAllocator *, floor + 3> slabs;
    pool.set_full_collection_cache_target(slabs.size());
    for(auto &slab: slabs)
        slab = pool.acquire_slab();
    for(auto *slab: slabs)
        pool.return_empty_slab(slab);
    ASSERT_EQ(slabs.size(), pool.empty_slab_cache_size_for_testing());

    pool.set_full_collection_cache_target(0);
    ASSERT_EQ(floor, pool.empty_slab_cache_size_for_testing());
    for(size_t i = 0; i < floor; ++i)
        EXPECT_EQ(slabs[slabs.size() - 1 - i], pool.acquire_slab());
}

TEST(SlabPool, FullCollectionResizesCacheWithLiveOrdinarySlabs)
{
    test::VmTestContext context;
    auto &vm = context.vm();
    auto *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    vm.set_allocation_budget_for_testing(0);
    auto &pool = vm.get_slab_pool();
    constexpr size_t floor = SlabPool::MinimumCacheCapacity;
    {
        // Two 24 KiB tuples fit per ordinary slab. Also keep a dedicated
        // mapping live, which cannot supply an ordinary destination slab.
        constexpr size_t count = 2 * (floor + 4);
        StackRoot<TValue<Tuple>> roots(
            thread, thread->make_object_value<Tuple>(count + 1));
        for(size_t i = 0; i <= count; ++i)
        {
            auto child =
                thread->make_object_value<Tuple>(i == count ? 9000 : 3072);
            roots.extract()->initialize_item_unchecked(thread, i,
                                                       child.raw_value());
        }
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_TRUE(context.collect_at_safepoint());
        size_t ordinary = 0;
        vm.old_heap_for_testing().visit_slabs([&](SlabAllocator &slab) {
            if(slab.size() == DefaultSlabSize)
                ++ordinary;
        });
        ASSERT_GT(ordinary, floor);
        EXPECT_EQ(ordinary, pool.empty_slab_cache_size_for_testing());
    }
    ASSERT_TRUE(context.collect_at_safepoint());
    EXPECT_EQ(floor, pool.empty_slab_cache_size_for_testing());
}

TEST(SlabPool, EmptyCustomSizedOrdinarySlabIsCachedAndReused)
{
    constexpr size_t CustomSlabSize = SlabLookupGranuleSize;
    SlabPool heap(CustomSlabSize);
    char *first = nullptr;
    char *second = nullptr;

    {
        BumpHeap local_heap(heap, value_collectible_ptr_tag);
        first = local_heap.allocate(sizeof(HeapObject));
    }

    EXPECT_FALSE(heap.contains_active_address_for_testing(first));
    EXPECT_EQ(1u, heap.empty_slab_cache_size_for_testing());

    {
        BumpHeap local_heap(heap, value_collectible_ptr_tag);
        second = local_heap.allocate(sizeof(HeapObject));
        EXPECT_TRUE(heap.contains_active_address_for_testing(second));
    }

    EXPECT_EQ(first, second);
}

TEST(BumpHeapDeathTest, RejectsAllocationRoundingOverflow)
{
    SlabPool pool;
    BumpHeap heap(pool, value_collectible_ptr_tag);
    EXPECT_DEATH((void)heap.allocate(SIZE_MAX),
                 "large allocation size overflow");
}

TEST(BumpHeap, ChargesOnlyAcquiredSlabCapacity)
{
    SlabPool pool;
    SafepointRequests requests;
    AllocationPressure pressure(requests, 2 * DefaultSlabSize);
    BumpHeap heap(pool, value_collectible_ptr_tag, &pressure);
    heap.allocate(LargeAllocationSize - 1);
    EXPECT_FALSE(requests.pending());
    heap.allocate(LargeAllocationSize - 1);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.set_budget(DefaultSlabSize + value_collectible_ptr_tag);
    heap.allocate(DefaultSlabSize - 1);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST(BumpHeap, ResetRetainsOnlyTheOrdinaryCursorWithoutChargingPressure)
{
    SlabPool pool;
    SafepointRequests requests;
    AllocationPressure pressure(requests, 0);
    BumpHeap heap(pool, value_collectible_ptr_tag, &pressure);
    heap.allocate(LargeAllocationSize - 1);
    char *cursor = heap.allocate(LargeAllocationSize - 1);
    char *dedicated = heap.allocate(DefaultSlabSize);
    pressure.set_budget(DefaultSlabSize);

    EXPECT_EQ(2u, heap.ordinary_slab_count());
    heap.reset_after_collection();
    EXPECT_EQ(1u, heap.ordinary_slab_count());
    EXPECT_EQ(0u, heap.bytes_used());
    EXPECT_EQ(1u, pool.empty_slab_cache_size_for_testing());
    EXPECT_FALSE(pool.contains_active_address_for_testing(dedicated));
    EXPECT_EQ(cursor, heap.allocate(LargeAllocationSize - 1));
    EXPECT_FALSE(requests.pending());
    heap.allocate(LargeAllocationSize - 1);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
}

TEST(BumpHeap, MovesTransferThePressureAccount)
{
    SlabPool pool;
    SafepointRequests requests;
    AllocationPressure pressure(requests, 1);
    BumpHeap young(pool, value_collectible_ptr_tag, &pressure);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.reset();
    BumpHeap moved(std::move(young));
    moved.allocate(LargeAllocationSize);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.reset();
    BumpHeap destination(pool, value_collectible_ptr_tag);
    destination = std::move(moved);
    EXPECT_FALSE(requests.pending());
    destination.allocate(LargeAllocationSize);
    EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));

    requests.clear();
    pressure.reset();
    destination = BumpHeap(pool, value_collectible_ptr_tag);
    destination.allocate(LargeAllocationSize);
    EXPECT_FALSE(requests.pending());
}

TEST(BumpHeap, RefillAndDedicatedAllocationPreserveTheSmallSlabCursor)
{
    SlabPool pool(SlabLookupGranuleSize);
    BumpHeap other_heap(pool, value_collectible_ptr_tag);
    char *other = other_heap.allocate(1);
    SlabAllocator *other_slab = find_bump_slab(other_heap, other);
    ASSERT_NE(nullptr, other_slab);
    *other = 'x';
    constexpr size_t small_size = SlabLookupGranuleSize / 2;
    constexpr size_t large_size = LargeAllocationSize + 8;
    constexpr size_t large_extent = LargeAllocationSize + value_ptr_granularity;
    SlabAllocator *first_slab;
    SlabAllocator *second_slab;

    {
        BumpHeap heap(pool, value_immortal_ptr_tag);
        EXPECT_EQ(0u, heap.bytes_used());
        char *first = heap.allocate(small_size);
        EXPECT_EQ(small_size, heap.bytes_used());
        char *second = heap.allocate(small_size);
        EXPECT_EQ(2 * small_size, heap.bytes_used());
        char *large = heap.allocate(large_size);
        EXPECT_EQ(2 * small_size + large_extent, heap.bytes_used());
        first_slab = find_bump_slab(heap, first);
        second_slab = find_bump_slab(heap, second);
        SlabAllocator *large_slab = find_bump_slab(heap, large);
        ASSERT_NE(nullptr, large_slab);
        ASSERT_NE(first_slab, second_slab);
        ASSERT_NE(second_slab, large_slab);
        EXPECT_GE(static_cast<size_t>(large_slab->end() - large), large_extent);

        char *after_large = heap.allocate(1);
        EXPECT_EQ(second_slab, find_bump_slab(heap, after_large));
        EXPECT_EQ(second + small_size, after_large);
        EXPECT_EQ(2 * small_size + large_extent + value_ptr_granularity,
                  heap.bytes_used());
        for(char *memory: {first, second, large})
        {
            SlabAllocator *slab = find_bump_slab(heap, memory);
            ASSERT_NE(nullptr, slab);
            EXPECT_EQ(slab->start() + value_immortal_ptr_tag, memory);
        }

        heap.release_slabs();
        EXPECT_EQ(0u, heap.bytes_used());
        EXPECT_EQ(2u, pool.empty_slab_cache_size_for_testing());
        heap.release_slabs();
        EXPECT_EQ(2u, pool.empty_slab_cache_size_for_testing());
    }

    EXPECT_EQ(2u, pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ('x', *other);
    EXPECT_EQ(other_slab, find_bump_slab(other_heap, other_heap.allocate(1)));
    EXPECT_EQ(second_slab, pool.acquire_slab());
    EXPECT_EQ(first_slab, pool.acquire_slab());
}

TEST(BumpHeap, DestructionReturnsDedicatedAndOrdinarySlabs)
{
    // Use a pool size equal to the dedicated extent so both returns are visible
    // through the cache.
    SlabPool pool(LargeAllocationSize + value_collectible_ptr_tag);
    SlabAllocator *ordinary_slab;
    SlabAllocator *dedicated_slab;
    {
        BumpHeap heap(pool, value_collectible_ptr_tag);
        ordinary_slab = find_bump_slab(heap, heap.allocate(1));
        char *dedicated = heap.allocate(LargeAllocationSize);
        dedicated_slab = find_bump_slab(heap, dedicated);
        ASSERT_NE(nullptr, dedicated_slab);
        ASSERT_NE(ordinary_slab, dedicated_slab);
        EXPECT_EQ(2u, heap.ordinary_slab_count());
        EXPECT_EQ(dedicated_slab->start() + value_collectible_ptr_tag,
                  dedicated);
    }

    EXPECT_EQ(2u, pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(dedicated_slab, pool.acquire_slab());
    EXPECT_EQ(ordinary_slab, pool.acquire_slab());
}

TEST(BumpHeap, SlabVisitorFollowsMoveAndRelease)
{
    SlabPool pool(SlabLookupGranuleSize);
    BumpHeap heap(pool, value_immortal_ptr_tag);
    SlabAllocator *first =
        find_bump_slab(heap, heap.allocate(SlabLookupGranuleSize / 2));
    SlabAllocator *second =
        find_bump_slab(heap, heap.allocate(SlabLookupGranuleSize / 2));
    SlabAllocator *dedicated =
        find_bump_slab(heap, heap.allocate(LargeAllocationSize));
    ASSERT_NE(first, second);
    ASSERT_NE(first, dedicated);
    ASSERT_NE(second, dedicated);

    std::vector<SlabAllocator *> visited;
    auto record = [&](SlabAllocator &slab) { visited.push_back(&slab); };
    EXPECT_EQ(2u, heap.ordinary_slab_count());
    BumpHeap moved(std::move(heap));
    EXPECT_EQ(2u, moved.ordinary_slab_count());
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_EQ(0u, heap.ordinary_slab_count());
    // The moved-from heap has no slabs to visit.
    // NOLINTNEXTLINE(bugprone-use-after-move)
    heap.visit_slabs(record);
    EXPECT_TRUE(visited.empty());

    moved.visit_slabs(record);
    ASSERT_EQ(3u, visited.size());
    for(SlabAllocator *expected: {first, second, dedicated})
    {
        EXPECT_EQ(1, std::count(visited.begin(), visited.end(), expected));
    }

    visited.clear();
    moved.release_slabs();
    EXPECT_EQ(0u, moved.ordinary_slab_count());
    moved.visit_slabs(record);
    EXPECT_TRUE(visited.empty());
}

TEST(BumpHeap, StandardSwapTransfersPoolsOffsetsAndAllocationState)
{
    SlabPool left_pool(SlabLookupGranuleSize);
    SlabPool right_pool(SlabLookupGranuleSize);
    SlabAllocator *left_slab;
    SlabAllocator *right_slab;
    SlabAllocator *left_refill;
    SlabAllocator *right_refill;
    {
        BumpHeap left(left_pool, value_collectible_ptr_tag);
        BumpHeap right(right_pool, value_immortal_ptr_tag);
        char *left_first = left.allocate(value_ptr_granularity);
        char *right_first = right.allocate(2 * value_ptr_granularity);
        left_slab = find_bump_slab(left, left_first);
        right_slab = find_bump_slab(right, right_first);
        *left_first = 'l';
        *right_first = 'r';

        std::swap(left, right);
        EXPECT_EQ(0u, left_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(0u, right_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(2 * value_ptr_granularity, left.bytes_used());
        EXPECT_EQ(value_ptr_granularity, right.bytes_used());
        EXPECT_EQ(right_first + 2 * value_ptr_granularity, left.allocate(1));
        EXPECT_EQ(left_first + value_ptr_granularity, right.allocate(1));
        EXPECT_EQ('l', *left_first);
        EXPECT_EQ('r', *right_first);

        constexpr size_t refill_size =
            SlabLookupGranuleSize - value_ptr_granularity;
        char *left_next = left.allocate(refill_size);
        char *right_next = right.allocate(refill_size);
        left_refill = find_bump_slab(left, left_next);
        right_refill = find_bump_slab(right, right_next);
        ASSERT_NE(nullptr, left_refill);
        ASSERT_NE(nullptr, right_refill);
        EXPECT_EQ(left_refill->start() + value_immortal_ptr_tag, left_next);
        EXPECT_EQ(right_refill->start() + value_collectible_ptr_tag,
                  right_next);
    }

    EXPECT_EQ(2u, left_pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(2u, right_pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(right_refill, left_pool.acquire_slab());
    EXPECT_EQ(left_slab, left_pool.acquire_slab());
    EXPECT_EQ(left_refill, right_pool.acquire_slab());
    EXPECT_EQ(right_slab, right_pool.acquire_slab());
}

TEST(BumpHeap, MoveAssignmentReturnsTheDestinationsOldSlabs)
{
    SlabPool destination_pool;
    SlabPool source_pool;
    {
        BumpHeap destination(destination_pool, value_collectible_ptr_tag);
        BumpHeap source(source_pool, value_immortal_ptr_tag);
        SlabAllocator *old_destination_slab =
            find_bump_slab(destination, destination.allocate(1));
        char *original_source = source.allocate(1);

        destination = std::move(source);
        EXPECT_EQ(1u, destination.ordinary_slab_count());
        // NOLINTNEXTLINE(bugprone-use-after-move)
        EXPECT_EQ(0u, source.ordinary_slab_count());
        EXPECT_EQ(1u, destination_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(old_destination_slab, destination_pool.acquire_slab());
        EXPECT_EQ(0u, source_pool.empty_slab_cache_size_for_testing());
        // The moved-from heap has zero reserved bytes.
        // NOLINTNEXTLINE(bugprone-use-after-move)
        EXPECT_EQ(0u, source.bytes_used());
        source.release_slabs();

        BumpHeap &same_heap = destination;
        destination = std::move(same_heap);
        EXPECT_EQ(0u, source_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(original_source + value_ptr_granularity,
                  destination.allocate(1));
    }

    EXPECT_EQ(1u, source_pool.empty_slab_cache_size_for_testing());
}
