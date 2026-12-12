#include "builtin_types/tuple.h"
#include "memory/bump_heap.h"
#include "memory/slab_address_registry.h"
#include "memory/slab_bitmap.h"
#include "memory/stable_heap.h"
#include "memory/stable_size_class.h"
#include "memory/thread_local_heap.h"
#include "object_model/refcount.h"
#include "object_model/validity_cell.h"
#include "platform/virtual_memory.h"
#include "test_helpers.h"

#include <absl/cleanup/cleanup.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

using namespace cl;

namespace
{
    class ThrowingHeapObject : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::TestOnly;

        CL_DECLARE_STATIC_OBJECT_SIZE(ThrowingHeapObject);

        ThrowingHeapObject() : HeapObject(native_layout)
        {
            throw std::runtime_error("construction failed");
        }
    };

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

    std::vector<HeapObject *> valid_objects_in(SlabAllocator *slab)
    {
        std::vector<HeapObject *> objects;
        slab->tracked_bump_for_each_valid_object(
            [&objects](HeapObject *obj) { objects.push_back(obj); });
        return objects;
    }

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

    void finish_epoch_and_release_empty_slabs(ThreadLocalHeap &local_heap,
                                              SlabPool &heap,
                                              SlabAddressRegistry &registry)
    {
        std::vector<SlabAllocator *> slabs =
            local_heap.finish_reclamation_epoch();
        for(SlabAllocator *slab: slabs)
        {
            slab->tracked_bump_drop_epoch_discovery_pin();
            ThreadLocalHeap::release_slab_if_empty(&heap, &registry, slab);
        }
    }

    class StableHeapTest : public ::testing::Test
    {
    protected:
        ~StableHeapTest() override
        {
            SlabBitmap free_slots;
            heap.apply_sweep([&](const SlabAllocator &slab) {
                free_slots = slab.stable_all_free_bitmap();
                return std::cref(free_slots);
            });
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
        StableHeap heap{pool};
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

TEST(SlabAllocator, BackpointerMatchesRegistryThroughLastOrdinarySlot)
{
    SlabAddressRegistry registry;
    SlabPool pool;
    ThreadLocalHeap heap(&pool, &registry, value_refcounted_ptr_tag);
    HeapAllocation first = heap.allocate(value_ptr_granularity);
    EXPECT_EQ(first.slab, SlabAllocator::from_object(first.memory));
    constexpr size_t slots =
        (DefaultSlabSize - value_refcounted_ptr_tag) / value_ptr_granularity;
    for(size_t i = 1; i < slots; ++i)
    {
        HeapAllocation slot = heap.allocate(value_ptr_granularity);
        ASSERT_EQ(first.slab, slot.slab);
        EXPECT_EQ(registry.find_slab_unlocked(slot.memory),
                  SlabAllocator::from_object(slot.memory));
    }
    EXPECT_NE(first.slab, heap.allocate(value_ptr_granularity).slab);
    EXPECT_EQ(first.slab, SlabAllocator::from_object(first.memory));
}

TEST(SlabAllocator, UsesOnlyCompleteAlignedSlots)
{
    SlabAllocator slab(64);
    slab.initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);

    EXPECT_NE(nullptr, slab.tracked_bump_allocate(value_ptr_granularity));
    EXPECT_EQ(nullptr, slab.tracked_bump_allocate(1));

    SlabAllocator overflow_slab(64);
    overflow_slab.initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);
    EXPECT_EQ(nullptr, overflow_slab.tracked_bump_allocate(SIZE_MAX));
}

TEST(SlabAllocator, BumpPreservesTagAndCursorOnFailedAllocation)
{
    for(size_t offset: {value_refcounted_ptr_tag, value_interned_ptr_tag})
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
    constexpr size_t offset = value_refcounted_ptr_tag;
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
    SlabAllocator slab(value_refcounted_ptr_tag + count * stride);
    slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag, stride);
    SlabBitmap all_free = slab.stable_all_free_bitmap();
    auto dead_slots = [&](const SlabBitmap &completed) {
        std::vector<char *> result;
        slab.stable_for_each_dead_slot(
            completed, [&](char *slot) { result.push_back(slot); });
        return result;
    };
    EXPECT_TRUE(dead_slots(all_free).empty());

    std::vector<char *> slots;
    for(size_t i = 0; i < count; ++i)
    {
        slots.push_back(slab.stable_allocate());
    }
    EXPECT_EQ(slots, dead_slots(all_free));
    EXPECT_TRUE(dead_slots(SlabBitmap{}).empty());

    // Leave a hole and a slot that a copy will occupy during tracing.
    slab.stable_release_slot(slots[1]);
    slab.stable_release_slot(slots[2]);
    SlabBitmap completed{};
    for(size_t i: {0u, 1u, 2u, 63u, 64u})
    {
        completed.set(i);
    }
    ASSERT_EQ(slots[1], slab.stable_allocate());
    completed.clear(1);
    const SlabBitmap before = completed;
    const std::vector<char *> expected{slots[0], slots[63], slots[64]};
    EXPECT_EQ(expected, dead_slots(completed));
    EXPECT_EQ(expected, dead_slots(completed));
    EXPECT_TRUE(std::ranges::equal(before.words(), completed.words()));
    EXPECT_EQ(slots[2], slab.stable_allocate());
    EXPECT_EQ(nullptr, slab.stable_allocate());

    slab.stable_apply_sweep(all_free);
    slab.stable_deinitialize();
}

TEST(StableSizeClass, SweepReusesOlderSlabAndReturnsEmptySlabs)
{
    using BitmapByValue = decltype([](const SlabAllocator &slab) {
        return slab.stable_all_free_bitmap();
    });
    static_assert(!std::is_constructible_v<FreeBitmapForSlab, BitmapByValue>);

    constexpr size_t stride = 64;
    constexpr size_t slots_per_slab = SlabBitmap::WordBits + 1;
    SlabPool pool(value_refcounted_ptr_tag + slots_per_slab * stride);
    StableSizeClass size_class(pool, stride);
    auto retire_all = [&] {
        SlabBitmap free_slots;
        size_class.apply_sweep([&](const SlabAllocator &slab) {
            free_slots = slab.stable_all_free_bitmap();
            return std::cref(free_slots);
        });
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
    EXPECT_EQ(older->start() + value_refcounted_ptr_tag, hole);
    for(size_t index = 0; index < slots_per_slab; ++index)
    {
        (void)size_class.allocate();
    }
    ASSERT_EQ(2u, collect_slabs().size());

    SlabBitmap older_free = older->stable_all_free_bitmap();
    older_free.clear(older->stable_slot_index(survivor));
    SlabBitmap newer_full{};
    size_class.apply_sweep([&](const SlabAllocator &slab) {
        return std::cref(&slab == older ? older_free : newer_full);
    });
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

TEST_F(StableHeapTest, SelectsSmallestFittingRegularSizeClass)
{
    constexpr size_t max_stride = 16 * 1024;
    size_t expected_slabs = 0;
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
        EXPECT_EQ(slab->start() + value_refcounted_ptr_tag, first);
        EXPECT_EQ(first + stride, heap.allocate(stride - 1));
        EXPECT_EQ(first + 2 * stride, heap.allocate(stride));
        EXPECT_EQ(++expected_slabs, slab_count());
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
    const SlabAllocator *retired_slab = find_slab(retired);
    const SlabAllocator *survivor_slab = find_slab(survivor);
    ASSERT_NE(nullptr, retired_slab);
    ASSERT_NE(nullptr, survivor_slab);
    ASSERT_NE(retired_slab, survivor_slab);
    EXPECT_EQ(survivor_slab, SlabAllocator::from_object(survivor));
    EXPECT_EQ(4u, slab_count());
    for(const SlabAllocator *slab: {retired_slab, survivor_slab})
    {
        auto free_slots = slab->stable_all_free_bitmap();
        EXPECT_EQ(1u, free_slots.words()[0]);
        for(size_t index = 1; index < free_slots.words().size(); ++index)
        {
            EXPECT_EQ(0u, free_slots.words()[index]);
        }
        EXPECT_EQ(0u, slab->size() % SlabLookupGranuleSize);
    }
    EXPECT_EQ(retired_slab->start() + value_refcounted_ptr_tag, retired);
    EXPECT_EQ(survivor_slab->start() + value_refcounted_ptr_tag, survivor);
    std::vector<char *> dead;
    auto collect = [&](char *slot) { dead.push_back(slot); };
    retired_slab->stable_for_each_dead_slot(
        retired_slab->stable_all_free_bitmap(), collect);
    survivor_slab->stable_for_each_dead_slot(SlabBitmap{}, collect);
    EXPECT_EQ(std::vector<char *>{retired}, dead);
    ASSERT_GE(static_cast<size_t>(survivor_slab->end() - survivor),
              larger_extent);
    survivor[0] = 'a';
    survivor[larger_extent - 1] = 'z';

    std::array live{
        std::pair{find_slab(small_survivor), small_survivor},
        std::pair{find_slab(medium_survivor), medium_survivor},
        std::pair{survivor_slab, survivor},
    };
    SlabBitmap free_slots;
    heap.apply_sweep([&](const SlabAllocator &slab) {
        free_slots = slab.stable_all_free_bitmap();
        for(auto [live_slab, slot]: live)
        {
            if(live_slab == &slab)
            {
                free_slots.clear(slab.stable_slot_index(slot));
            }
        }
        return std::cref(free_slots);
    });
    EXPECT_EQ(3u, slab_count());
    ASSERT_EQ(survivor_slab, find_slab(survivor));
    EXPECT_EQ('a', survivor[0]);
    EXPECT_EQ('z', survivor[larger_extent - 1]);
    EXPECT_EQ(small_hole, heap.allocate(32));
    EXPECT_EQ(medium_hole, heap.allocate(64));
    EXPECT_EQ(3u, slab_count());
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
    SlabAllocator slab(value_refcounted_ptr_tag +
                       (SlabBitmap::WordBits + 1) * stride);
    slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag, stride);
    SlabBitmap free_slots = slab.stable_all_free_bitmap();
    // Slot zero would be visited before a malformed second word if the
    // visitor started before the entire bitmap had been validated.
    char *first = slab.stable_allocate();
    auto unexpected = [](char *) { std::abort(); };
    auto expect_invalid = [&] {
        EXPECT_DEATH(slab.stable_for_each_dead_slot(free_slots, unexpected),
                     "stable_sweep_is_valid");
        EXPECT_DEATH((void)slab.stable_apply_sweep(free_slots),
                     "stable_sweep_is_valid");
    };
    free_slots.set(SlabBitmap::WordBits + 1);
    expect_invalid();
    free_slots.clear(SlabBitmap::WordBits + 1);
    free_slots.set(2 * SlabBitmap::WordBits);
    expect_invalid();
    free_slots.clear(2 * SlabBitmap::WordBits);
    free_slots.clear(SlabBitmap::WordBits);
    expect_invalid();
    slab.stable_release_slot(first);
    slab.stable_deinitialize();
}

TEST(SlabAddressRegistry, RegistersAndUnregistersEveryGranule)
{
    SlabAllocator slab(3 * SlabLookupGranuleSize);
    slab.initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);
    SlabAddressRegistry registry;
    EXPECT_FALSE(registry.contains_address(slab.start()));

    registry.register_slab(slab);
    for(size_t offset = 0; offset < slab.size();
        offset += SlabLookupGranuleSize)
    {
        EXPECT_EQ(&slab, registry.find_slab_unlocked(slab.start() + offset));
    }
    EXPECT_TRUE(registry.contains_address(slab.end() - 1));
    EXPECT_FALSE(registry.contains_address(slab.end()));

    registry.unregister_slab(slab);
    for(size_t offset = 0; offset < slab.size();
        offset += SlabLookupGranuleSize)
    {
        EXPECT_EQ(nullptr, registry.find_slab_unlocked(slab.start() + offset));
    }
    EXPECT_FALSE(registry.contains_address(slab.end() - 1));
}

TEST(SlabPool, BumpHeapReusesReturnedThreadLocalSlab)
{
    SlabAddressRegistry registry;
    SlabPool pool;
    SlabAllocator *slab;

    {
        ThreadLocalHeap local_heap(&pool, &registry, value_refcounted_ptr_tag);
        HeapAllocation allocation = local_heap.allocate(sizeof(HeapObject));
        slab = allocation.slab;
        EXPECT_EQ(slab->start() + value_refcounted_ptr_tag, allocation.memory);
        EXPECT_TRUE(slab->is_initialized());
        EXPECT_EQ(slab, registry.find_slab_unlocked(allocation.memory));
        EXPECT_EQ(slab, SlabAllocator::from_object(allocation.memory));
    }

    ASSERT_EQ(1u, pool.empty_slab_cache_size_for_testing());
    EXPECT_FALSE(slab->is_initialized());
    EXPECT_FALSE(registry.contains_address(slab->start()));

    BumpHeap immortal_heap(pool, value_interned_ptr_tag);
    char *memory = immortal_heap.allocate(sizeof(HeapObject));
    ASSERT_EQ(slab, find_bump_slab(immortal_heap, memory));
    memory[0] = 1;
    EXPECT_EQ(slab, SlabAllocator::from_object(memory));
    EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(slab->start()) % DefaultSlabSize);
    EXPECT_EQ(0u, pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(slab->start() + value_interned_ptr_tag, memory);
    EXPECT_TRUE(slab->is_initialized());
    EXPECT_EQ(nullptr, registry.find_slab_unlocked(memory));
}

TEST(SlabPool, ReinitializesReturnedBumpSlabAsTrackedBump)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    slab->initialize(SlabMode::Bump, value_interned_ptr_tag);
    ASSERT_NE(nullptr, slab->bump_allocate(value_ptr_granularity));

    slab->bump_deinitialize();
    EXPECT_FALSE(slab->is_initialized());
    pool.return_empty_slab(slab);

    SlabAllocator *reused = pool.acquire_slab();
    ASSERT_EQ(slab, reused);
    reused->initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);
    EXPECT_EQ(0u, reused->tracked_bump_count_valid_objects_slow());
    EXPECT_EQ(reused->start() + value_refcounted_ptr_tag,
              reused->tracked_bump_allocate(value_ptr_granularity));
    reused->tracked_bump_deinitialize();
    pool.return_empty_slab(reused);
}

TEST(SlabPool, ReinitializesReturnedStableSlabAsBump)
{
    SlabPool pool;
    SlabAllocator *slab = pool.acquire_slab();
    slab->initialize(SlabMode::Stable, value_refcounted_ptr_tag, 64);
    char *slot = slab->stable_allocate();
    ASSERT_NE(nullptr, slot);
    EXPECT_EQ(slab, SlabAllocator::from_object(slot));
    EXPECT_EQ(0u, pool.count_valid_objects_in_tracked_bump_slabs_slow());
    slab->stable_release_slot(slot);
    slab->stable_deinitialize();
    pool.return_empty_slab(slab);

    SlabAllocator *reused = pool.acquire_slab();
    ASSERT_EQ(slab, reused);
    reused->initialize(SlabMode::Bump, value_interned_ptr_tag);
    EXPECT_EQ(reused->start() + value_interned_ptr_tag,
              reused->bump_allocate(value_ptr_granularity));
    reused->bump_deinitialize();
    pool.return_empty_slab(reused);
}

TEST(SlabPool, CountsValidObjectsOnlyInTrackedBumpSlabs)
{
    SlabAddressRegistry registry;
    SlabPool pool;
    SlabAllocator *uninitialized = pool.acquire_slab();
    EXPECT_FALSE(uninitialized->is_initialized());

    SlabAllocator *bump = pool.acquire_slab();
    bump->initialize(SlabMode::Bump, value_interned_ptr_tag);
    ASSERT_NE(nullptr, bump->bump_allocate(sizeof(ValidityCell)));
    EXPECT_EQ(0u, pool.count_valid_objects_in_tracked_bump_slabs_slow());

    ThreadLocalHeap local_heap(&pool, &registry, value_refcounted_ptr_tag);
    auto *object =
        local_heap.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable);
    EXPECT_EQ(1u, pool.count_valid_objects_in_tracked_bump_slabs_slow());

    SlabAllocator *tracked = registry.find_slab_unlocked(object);
    ASSERT_NE(nullptr, tracked);
    tracked->tracked_bump_clear_valid_object(object);
    EXPECT_EQ(0u, pool.count_valid_objects_in_tracked_bump_slabs_slow());
}

TEST(SlabAllocatorDeathTest, RejectsInvalidStableLayouts)
{
    SlabAllocator slab(64);
    EXPECT_DEATH(slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag),
                 "invalid stable slab layout");
#ifndef NDEBUG
    EXPECT_DEATH(
        slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag, 48),
        "stride % value_ptr_granularity == 0");
#endif
    EXPECT_DEATH(
        slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag, 64),
        "stable slab slot count out of range");

    SlabAllocator too_large(DefaultSlabSize + value_refcounted_ptr_tag +
                            value_ptr_granularity);
    EXPECT_DEATH(too_large.initialize(SlabMode::Stable,
                                      value_refcounted_ptr_tag,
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
    SlabAllocator slab(value_refcounted_ptr_tag + stride);
    slab.initialize(SlabMode::Stable, value_refcounted_ptr_tag, stride);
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
    EXPECT_DEATH(slab.tracked_bump_allocate(32), "TrackedBump");
}

TEST(SlabAllocatorDeathTest, RejectsAllocationInWrongBumpMode)
{
    SlabAllocator slab(64);
    slab.initialize(SlabMode::Bump, value_interned_ptr_tag);
    EXPECT_DEATH(slab.tracked_bump_allocate(32), "SlabMode::TrackedBump");

    slab.bump_deinitialize();
    slab.initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);
    EXPECT_DEATH(slab.bump_allocate(32), "SlabMode::Bump");
}

TEST(SlabAddressRegistryDeathTest, RejectsUninitializedSlab)
{
    SlabAddressRegistry registry;
    SlabAllocator slab(SlabLookupGranuleSize);
    EXPECT_DEATH(registry.register_slab(slab), "is_initialized");
    EXPECT_DEATH(registry.unregister_slab(slab), "is_initialized");
}

TEST(SlabPoolDeathTest, RejectsReturningInitializedSlab)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    SlabAllocator *slab = heap.acquire_slab();
    slab->initialize(SlabMode::TrackedBump, value_refcounted_ptr_tag);
    EXPECT_DEATH(heap.return_empty_slab(slab), "is_initialized");
    slab->tracked_bump_deinitialize();
    heap.return_empty_slab(slab);
}
#endif

TEST(SlabPool, SlabMapFindsAllocatedAddresses)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;

    EXPECT_NE(nullptr, registry.find_slab_unlocked(memory));
}

TEST(SlabPool, VmRegistryOnlyFindsRefcountedSlabs)
{
    test::VmTestContext context;
    auto &vm = context.vm();
    ThreadState::ActivationScope activation(context.thread());
    SlabPool &pool = vm.get_slab_pool();
    uint64_t tracked_before =
        pool.count_valid_objects_in_tracked_bump_slabs_slow();
    auto *ordinary = context.thread()->make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable);
    EXPECT_EQ(tracked_before + 1,
              pool.count_valid_objects_in_tracked_bump_slabs_slow());

    size_t immortal_before = vm.immortal_bytes_reserved_for_testing();
    auto *interned =
        vm.get_or_create_interned_string_raw(L"shared-slab-registry-test");
    auto *immortal = vm.make_immortal_object_raw<Tuple>(0);
    EXPECT_EQ(tracked_before + 1,
              pool.count_valid_objects_in_tracked_bump_slabs_slow());
    EXPECT_GT(vm.immortal_bytes_reserved_for_testing(), immortal_before);

    auto &registry = vm.slab_address_registry();
    SlabAllocator *ordinary_slab = registry.find_slab_unlocked(ordinary);
    ASSERT_NE(nullptr, ordinary_slab);
    auto ordinary_objects = valid_objects_in(ordinary_slab);
    EXPECT_NE(
        ordinary_objects.end(),
        std::find(ordinary_objects.begin(), ordinary_objects.end(), ordinary));
    EXPECT_EQ(value_refcounted_ptr_tag,
              reinterpret_cast<uintptr_t>(ordinary) % value_ptr_granularity);
    EXPECT_EQ(interned, vm.get_or_create_interned_string_raw(
                            L"shared-slab-registry-test"));

    for(HeapObject *object: {static_cast<HeapObject *>(interned),
                             static_cast<HeapObject *>(immortal)})
    {
        EXPECT_EQ(nullptr, registry.find_slab_unlocked(object));
        EXPECT_EQ(value_interned_ptr_tag,
                  reinterpret_cast<uintptr_t>(object) % value_ptr_granularity);
        EXPECT_TRUE(object->is_non_moving());
        EXPECT_EQ(-1, object->refcount());
    }
}

TEST(SlabPool, ImmortalConstructionCanAllocateAnImmortalObject)
{
    test::VmTestContext context;
    auto &vm = context.vm();
    ThreadState::ActivationScope activation(context.thread());
    auto *object = vm.make_immortal_internal_raw<ReentrantImmortalObject>(vm);
    ASSERT_NE(nullptr, object->nested);
    EXPECT_EQ(-1, object->refcount());
    EXPECT_EQ(-1, object->nested->refcount());
}

TEST(SlabPool, ThreadLocalHeapPinsActiveAllocatorSlab)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    char *memory;

    {
        ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
        memory = local_heap.allocate(sizeof(HeapObject)).memory;
        SlabAllocator *slab = registry.find_slab_unlocked(memory);

        EXPECT_EQ(2u, slab->slab_pin_count());
        EXPECT_EQ(1u, local_heap.epoch_slab_count());
        EXPECT_EQ(0u,
                  local_heap.ordinary_inactive_slabs_since_reclamation_count());
    }

    EXPECT_FALSE(registry.contains_address(memory));
}

TEST(SlabPool, OrdinaryRawAllocationDoesNotPinObject)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = registry.find_slab_unlocked(memory);

    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->tracked_bump_count_valid_objects_slow());
}

TEST(SlabPool, OpeningNewOrdinarySlabDropsPreviousActivePin)
{
    SlabAddressRegistry registry;
    SlabPool heap(SlabLookupGranuleSize);
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *first = local_heap.allocate(SlabLookupGranuleSize / 2).memory;
    SlabAllocator *first_slab = registry.find_slab_unlocked(first);
    ASSERT_EQ(2u, first_slab->slab_pin_count());

    char *second = local_heap.allocate(SlabLookupGranuleSize / 2).memory;
    SlabAllocator *second_slab = registry.find_slab_unlocked(second);

    EXPECT_NE(first_slab, second_slab);
    EXPECT_TRUE(registry.contains_address(first));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(2u, second_slab->slab_pin_count());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(1u, local_heap.ordinary_inactive_slabs_since_reclamation_count());
}

TEST(SlabPool, SwitchingThreadLocalHeapToNewSlabsDropsPreviousActivePin)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
    char *first = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *first_slab = registry.find_slab_unlocked(first);
    ASSERT_EQ(2u, first_slab->slab_pin_count());

    local_heap.switch_to_new_slabs();
    char *second = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *second_slab = registry.find_slab_unlocked(second);

    EXPECT_NE(first_slab, second_slab);
    EXPECT_TRUE(registry.contains_address(first));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(2u, second_slab->slab_pin_count());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(1u, local_heap.ordinary_inactive_slabs_since_reclamation_count());
}

TEST(SlabPool, VmBootstrapSwitchesDefaultThreadToFreshSlab)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active_thread(thread);
    ValidityCell *object = thread->make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable);
    EXPECT_EQ(ValidityCellDependencyMutability::Mutable,
              object->dependency_mutability());
    SlabAllocator *slab =
        context.vm().slab_address_registry().find_slab_unlocked(object);

    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(1u, slab->tracked_bump_count_valid_objects_slow());
}

TEST(SlabPool, DedicatedLargeRawAllocationHasEpochPin)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    SlabAllocator *slab = registry.find_slab_unlocked(memory);

    EXPECT_EQ(1u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->tracked_bump_count_valid_objects_slow());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(LargeAllocationSize,
              local_heap.dedicated_large_bytes_since_reclamation_count());
}

TEST(SlabPool, NonAlignedDedicatedAllocationReservesRoundedExtent)
{
    constexpr size_t allocation_size = LargeAllocationSize + 8;
    constexpr size_t rounded_size =
        (allocation_size + value_ptr_granularity - 1) &
        ~(value_ptr_granularity - 1);

    for(size_t offset: {value_refcounted_ptr_tag, value_interned_ptr_tag})
    {
        SlabAddressRegistry registry;
        SlabPool heap;
        ThreadLocalHeap local_heap(&heap, &registry, offset);
        HeapAllocation allocation = local_heap.allocate(allocation_size);
        EXPECT_EQ(allocation.slab,
                  registry.find_slab_unlocked(allocation.memory));
        EXPECT_EQ(allocation.slab->start() + offset, allocation.memory);
        EXPECT_GE(
            static_cast<size_t>(allocation.slab->end() - allocation.memory),
            rounded_size);
    }
}

TEST(SlabPool, DedicatedLargeAbandonedAllocationReleasesAfterEpochFinish)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    ASSERT_TRUE(registry.contains_address(memory));

    finish_epoch_and_release_empty_slabs(local_heap, heap, registry);

    EXPECT_FALSE(registry.contains_address(memory));
    EXPECT_EQ(1u, local_heap.epoch_slab_count());
    EXPECT_EQ(0u, local_heap.dedicated_large_bytes_since_reclamation_count());
}

TEST(SlabPool, EmptyOrdinarySlabIsCachedAndReused)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    char *first = nullptr;
    char *second = nullptr;

    {
        ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
        first = local_heap.allocate(sizeof(HeapObject)).memory;
    }

    EXPECT_FALSE(registry.contains_address(first));
    EXPECT_EQ(1u, heap.empty_slab_cache_size_for_testing());

    {
        ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
        second = local_heap.allocate(sizeof(HeapObject)).memory;
        EXPECT_TRUE(registry.contains_address(second));
    }

    EXPECT_EQ(first, second);
}

TEST(SlabPool, EmptyCustomSizedOrdinarySlabIsCachedAndReused)
{
    constexpr size_t CustomSlabSize = SlabLookupGranuleSize;
    SlabAddressRegistry registry;
    SlabPool heap(CustomSlabSize);
    char *first = nullptr;
    char *second = nullptr;

    {
        ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
        first = local_heap.allocate(sizeof(HeapObject)).memory;
    }

    EXPECT_FALSE(registry.contains_address(first));
    EXPECT_EQ(1u, heap.empty_slab_cache_size_for_testing());

    {
        ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);
        second = local_heap.allocate(sizeof(HeapObject)).memory;
        EXPECT_TRUE(registry.contains_address(second));
    }

    EXPECT_EQ(first, second);
}

TEST(SlabPool, DedicatedLargeAbandonedAllocationIsNotCached)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    finish_epoch_and_release_empty_slabs(local_heap, heap, registry);

    EXPECT_FALSE(registry.contains_address(memory));
    EXPECT_EQ(0u, heap.empty_slab_cache_size_for_testing());
}

TEST(SlabPool, ThreadLocalHeapAdoptsEpochStateByMove)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap parent(&heap, &registry, value_refcounted_ptr_tag);
    char *first;
    char *second;
    char *large;
    SlabAllocator *first_slab;
    SlabAllocator *second_slab;
    SlabAllocator *large_slab;

    {
        ThreadLocalHeap child(&heap, &registry, value_refcounted_ptr_tag);
        first = child.allocate(sizeof(HeapObject)).memory;
        first_slab = registry.find_slab_unlocked(first);
        child.switch_to_new_slabs();
        second = child.allocate(sizeof(HeapObject)).memory;
        second_slab = registry.find_slab_unlocked(second);
        large = child.allocate(LargeAllocationSize).memory;
        large_slab = registry.find_slab_unlocked(large);

        ASSERT_EQ(3u, child.epoch_slab_count());
        ASSERT_EQ(1u, child.ordinary_inactive_slabs_since_reclamation_count());
        ASSERT_EQ(LargeAllocationSize,
                  child.dedicated_large_bytes_since_reclamation_count());

        parent.adopt_epoch_state_from(child);

        EXPECT_EQ(4u, parent.epoch_slab_count());
        EXPECT_EQ(1u, parent.ordinary_inactive_slabs_since_reclamation_count());
        EXPECT_EQ(LargeAllocationSize,
                  parent.dedicated_large_bytes_since_reclamation_count());
        EXPECT_EQ(0u, child.epoch_slab_count());
        EXPECT_EQ(0u, child.ordinary_inactive_slabs_since_reclamation_count());
        EXPECT_EQ(0u, child.dedicated_large_bytes_since_reclamation_count());
    }

    EXPECT_TRUE(registry.contains_address(first));
    EXPECT_TRUE(registry.contains_address(second));
    EXPECT_TRUE(registry.contains_address(large));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(1u, second_slab->slab_pin_count());
    EXPECT_EQ(1u, large_slab->slab_pin_count());
}

TEST(SlabPool, OrdinarySlowPathRequestsSafepointAtEpochSlabLimit)
{
    SlabAddressRegistry registry;
    SlabPool heap(SlabLookupGranuleSize);
    bool safepoint_requested = false;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag,
                               &safepoint_requested);
    char *memory = nullptr;

    while(local_heap.inactive_epoch_slab_count() <=
          ThreadLocalHeap::ReclamationPolicyInactiveEpochSlabLimit)
    {
        memory = local_heap.allocate(SlabLookupGranuleSize / 2).memory;
        ASSERT_NE(nullptr, memory);
        if(local_heap.inactive_epoch_slab_count() <=
           ThreadLocalHeap::ReclamationPolicyInactiveEpochSlabLimit)
        {
            EXPECT_FALSE(safepoint_requested);
        }
    }

    EXPECT_TRUE(safepoint_requested);
}

TEST(SlabPool, DedicatedLargeSlowPathRequestsSafepointAtByteLimit)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    bool safepoint_requested = false;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag,
                               &safepoint_requested);

    while(local_heap.dedicated_large_bytes_since_reclamation_count() <=
          ThreadLocalHeap::ReclamationPolicyDedicatedLargeBytesLimit)
    {
        char *memory = local_heap.allocate(LargeAllocationSize).memory;
        ASSERT_NE(nullptr, memory);
        if(local_heap.dedicated_large_bytes_since_reclamation_count() <=
           ThreadLocalHeap::ReclamationPolicyDedicatedLargeBytesLimit)
        {
            EXPECT_FALSE(safepoint_requested);
        }
    }

    EXPECT_TRUE(safepoint_requested);
}

TEST(SlabPool, FailedOrdinaryConstructionLeavesActiveSlabUnmarked)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = registry.find_slab_unlocked(memory);
    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->tracked_bump_count_valid_objects_slow());
}

TEST(SlabPool, SuccessfulConstructionMarksValidObject)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    ValidityCell *object =
        local_heap.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable);
    SlabAllocator *slab = registry.find_slab_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
    EXPECT_EQ(1u, slab->tracked_bump_count_valid_objects_slow());
}

TEST(SlabPool, FailedConstructionDoesNotMarkValidObject)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = registry.find_slab_unlocked(memory);
    EXPECT_EQ(0u, slab->tracked_bump_count_valid_objects_slow());
}

TEST(SlabPool, ConstructionUsesStorageMovementPolicyBeforePublication)
{
    auto check_policy = []<InitialMobilityPolicy policy>() {
        SlabAddressRegistry registry;
        SlabPool heap(SlabLookupGranuleSize);
        constexpr size_t offset = policy == InitialMobilityPolicy::NonMoving
                                      ? value_interned_ptr_tag
                                      : value_refcounted_ptr_tag;
        ThreadLocalHeap local_heap(&heap, &registry, offset);
        auto check = [&](HeapObject *object) {
            EXPECT_EQ(policy == InitialMobilityPolicy::NonMoving,
                      object->is_non_moving());
            EXPECT_EQ(HeapGenerationState::Old, object->generation_state());
            EXPECT_EQ(HeapLifecycleState::Normal, object->lifecycle_state());
            EXPECT_EQ(0, object->refcount());
            EXPECT_FALSE(object->is_forwarded());
            auto objects =
                valid_objects_in(registry.find_slab_unlocked(object));
            EXPECT_NE(objects.end(),
                      std::find(objects.begin(), objects.end(), object));
        };
        SlabAllocator *first_slab = nullptr;
        SlabAllocator *last_slab = nullptr;
        // Enough small objects to cross a slab boundary on each storage policy.
        for(size_t idx = 0;
            idx < SlabLookupGranuleSize / value_ptr_granularity + 1; ++idx)
        {
            auto *object = local_heap.make<ValidityCell, policy>(
                ValidityCellDependencyMutability::Mutable);
            check(object);
            last_slab = registry.find_slab_unlocked(object);
            if(first_slab == nullptr)
            {
                first_slab = last_slab;
            }
        }
        EXPECT_NE(first_slab, last_slab);
        check(local_heap.make<Tuple, policy>(
            BootstrapObjectTag{}, LargeAllocationSize / sizeof(Value)));
    };
    check_policy.operator()<InitialMobilityPolicy::Movable>();
    check_policy.operator()<InitialMobilityPolicy::NonMoving>();
}

#ifndef NDEBUG
TEST(SlabPoolDeathTest, RejectsConstructionPolicyThatDisagreesWithStorage)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap managed_local(&heap, &registry, value_refcounted_ptr_tag);
    ThreadLocalHeap interned_local(&heap, &registry, value_interned_ptr_tag);
    EXPECT_DEATH(
        (managed_local.make<ValidityCell, InitialMobilityPolicy::NonMoving>(
            ValidityCellDependencyMutability::Mutable)),
        "initial_mobility_policy");
    EXPECT_DEATH(
        (interned_local.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable)),
        "initial_mobility_policy");
}
#endif

TEST(SlabPool, ValidObjectIterationSkipsAbandonedBumpGaps)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);
    ValidityCell *object =
        local_heap.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable);
    SlabAllocator *slab = registry.find_slab_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
}

TEST(SlabPool, DedicatedLargeObjectMarksOnlyBitZero)
{
    SlabAddressRegistry registry;
    SlabPool heap;
    ThreadLocalHeap local_heap(&heap, &registry, value_refcounted_ptr_tag);

    Tuple *object = local_heap.make<Tuple, InitialMobilityPolicy::Movable>(
        BootstrapObjectTag{}, LargeAllocationSize / sizeof(Value));
    SlabAllocator *slab = registry.find_slab_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
    EXPECT_EQ(slab->tracked_bump_first_object_slot(),
              reinterpret_cast<char *>(object));
    EXPECT_EQ(1u, slab->slab_pin_count());
}

TEST(BumpHeapDeathTest, RejectsAllocationRoundingOverflow)
{
    SlabPool pool;
    BumpHeap heap(pool, value_refcounted_ptr_tag);
    EXPECT_DEATH((void)heap.allocate(SIZE_MAX),
                 "large allocation size overflow");
}

TEST(BumpHeap, RefillAndDedicatedAllocationPreserveTheSmallSlabCursor)
{
    SlabPool pool(SlabLookupGranuleSize);
    BumpHeap other_heap(pool, value_refcounted_ptr_tag);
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
        BumpHeap heap(pool, value_interned_ptr_tag);
        EXPECT_EQ(0u, heap.bytes_reserved_for_testing());
        char *first = heap.allocate(small_size);
        EXPECT_EQ(small_size, heap.bytes_reserved_for_testing());
        char *second = heap.allocate(small_size);
        EXPECT_EQ(2 * small_size, heap.bytes_reserved_for_testing());
        char *large = heap.allocate(large_size);
        EXPECT_EQ(2 * small_size + large_extent,
                  heap.bytes_reserved_for_testing());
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
                  heap.bytes_reserved_for_testing());
        for(char *memory: {first, second, large})
        {
            SlabAllocator *slab = find_bump_slab(heap, memory);
            ASSERT_NE(nullptr, slab);
            EXPECT_EQ(0u, slab->slab_pin_count());
            EXPECT_EQ(slab->start() + value_interned_ptr_tag, memory);
        }

        heap.release_slabs();
        EXPECT_EQ(0u, heap.bytes_reserved_for_testing());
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
    SlabPool pool(LargeAllocationSize + value_refcounted_ptr_tag);
    SlabAllocator *ordinary_slab;
    SlabAllocator *dedicated_slab;
    {
        BumpHeap heap(pool, value_refcounted_ptr_tag);
        ordinary_slab = find_bump_slab(heap, heap.allocate(1));
        char *dedicated = heap.allocate(LargeAllocationSize);
        dedicated_slab = find_bump_slab(heap, dedicated);
        ASSERT_NE(nullptr, dedicated_slab);
        ASSERT_NE(ordinary_slab, dedicated_slab);
        EXPECT_EQ(dedicated_slab->start() + value_refcounted_ptr_tag,
                  dedicated);
    }

    EXPECT_EQ(2u, pool.empty_slab_cache_size_for_testing());
    EXPECT_EQ(dedicated_slab, pool.acquire_slab());
    EXPECT_EQ(ordinary_slab, pool.acquire_slab());
}

TEST(BumpHeap, SlabVisitorFollowsMoveAndRelease)
{
    SlabPool pool(SlabLookupGranuleSize);
    BumpHeap heap(pool, value_interned_ptr_tag);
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
    BumpHeap moved(std::move(heap));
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
        BumpHeap left(left_pool, value_refcounted_ptr_tag);
        BumpHeap right(right_pool, value_interned_ptr_tag);
        char *left_first = left.allocate(value_ptr_granularity);
        char *right_first = right.allocate(2 * value_ptr_granularity);
        left_slab = find_bump_slab(left, left_first);
        right_slab = find_bump_slab(right, right_first);
        *left_first = 'l';
        *right_first = 'r';

        std::swap(left, right);
        EXPECT_EQ(0u, left_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(0u, right_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(2 * value_ptr_granularity, left.bytes_reserved_for_testing());
        EXPECT_EQ(value_ptr_granularity, right.bytes_reserved_for_testing());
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
        EXPECT_EQ(left_refill->start() + value_interned_ptr_tag, left_next);
        EXPECT_EQ(right_refill->start() + value_refcounted_ptr_tag, right_next);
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
        BumpHeap destination(destination_pool, value_refcounted_ptr_tag);
        BumpHeap source(source_pool, value_interned_ptr_tag);
        SlabAllocator *old_destination_slab =
            find_bump_slab(destination, destination.allocate(1));
        char *original_source = source.allocate(1);

        destination = std::move(source);
        EXPECT_EQ(1u, destination_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(old_destination_slab, destination_pool.acquire_slab());
        EXPECT_EQ(0u, source_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(0u, source.bytes_reserved_for_testing());
        source.release_slabs();

        BumpHeap &same_heap = destination;
        destination = std::move(same_heap);
        EXPECT_EQ(0u, source_pool.empty_slab_cache_size_for_testing());
        EXPECT_EQ(original_source + value_ptr_granularity,
                  destination.allocate(1));
    }

    EXPECT_EQ(1u, source_pool.empty_slab_cache_size_for_testing());
}
