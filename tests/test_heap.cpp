#include "builtin_types/tuple.h"
#include "memory/slab_address_registry.h"
#include "memory/thread_local_heap.h"
#include "object_model/refcount.h"
#include "object_model/validity_cell.h"
#include "test_helpers.h"

#include <algorithm>
#include <gtest/gtest.h>
#include <new>
#include <stdexcept>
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

    std::vector<HeapObject *> valid_objects_in(SlabAllocator *slab)
    {
        std::vector<HeapObject *> objects;
        slab->for_each_valid_object(
            [&objects](HeapObject *obj) { objects.push_back(obj); });
        return objects;
    }

    void finish_epoch_and_release_empty_slabs(ThreadLocalHeap &local_heap,
                                              GlobalHeap &heap)
    {
        std::vector<SlabAllocator *> slabs =
            local_heap.finish_reclamation_epoch();
        for(SlabAllocator *slab: slabs)
        {
            slab->drop_epoch_discovery_pin();
            heap.release_slab_if_empty(slab);
        }
    }

}  // namespace

TEST(SlabAllocator, UsesOnlyCompleteAlignedSlots)
{
    SlabAllocator slab(value_refcounted_ptr_tag, 64);

    EXPECT_NE(nullptr, slab.allocate(value_ptr_granularity));
    EXPECT_EQ(nullptr, slab.allocate(1));

    SlabAllocator overflow_slab(value_refcounted_ptr_tag, 64);
    EXPECT_EQ(nullptr, overflow_slab.allocate(SIZE_MAX));
}

TEST(SlabAddressRegistry, RegistersAndUnregistersEveryGranule)
{
    SlabAllocator slab(value_refcounted_ptr_tag, 3 * SlabLookupGranuleSize);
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

TEST(GlobalHeap, SlabMapFindsAllocatedAddresses)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;

    EXPECT_NE(nullptr, heap.slab_for_address_unlocked(memory));
}

TEST(GlobalHeap, ThreadLocalHeapPinsActiveAllocatorSlab)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    char *memory;

    {
        ThreadLocalHeap local_heap(&heap);
        memory = local_heap.allocate(sizeof(HeapObject)).memory;
        SlabAllocator *slab = heap.slab_for_address_unlocked(memory);

        EXPECT_EQ(2u, slab->slab_pin_count());
        EXPECT_EQ(1u, local_heap.epoch_slab_count());
        EXPECT_EQ(0u,
                  local_heap.ordinary_inactive_slabs_since_reclamation_count());
    }

    EXPECT_FALSE(heap.has_slab_for_address_for_testing(memory));
}

TEST(GlobalHeap, OrdinaryRawAllocationDoesNotPinObject)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);

    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->count_valid_objects_slow());
}

TEST(GlobalHeap, OpeningNewOrdinarySlabDropsPreviousActivePin)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap(SlabLookupGranuleSize);
    ThreadLocalHeap local_heap(&heap);

    char *first = local_heap.allocate(SlabLookupGranuleSize / 2).memory;
    SlabAllocator *first_slab = heap.slab_for_address_unlocked(first);
    ASSERT_EQ(2u, first_slab->slab_pin_count());

    char *second = local_heap.allocate(SlabLookupGranuleSize / 2).memory;
    SlabAllocator *second_slab = heap.slab_for_address_unlocked(second);

    EXPECT_NE(first_slab, second_slab);
    EXPECT_TRUE(heap.has_slab_for_address_for_testing(first));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(2u, second_slab->slab_pin_count());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(1u, local_heap.ordinary_inactive_slabs_since_reclamation_count());
}

TEST(GlobalHeap, SwitchingThreadLocalHeapToNewSlabsDropsPreviousActivePin)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);
    char *first = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *first_slab = heap.slab_for_address_unlocked(first);
    ASSERT_EQ(2u, first_slab->slab_pin_count());

    local_heap.switch_to_new_slabs();
    char *second = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *second_slab = heap.slab_for_address_unlocked(second);

    EXPECT_NE(first_slab, second_slab);
    EXPECT_TRUE(heap.has_slab_for_address_for_testing(first));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(2u, second_slab->slab_pin_count());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(1u, local_heap.ordinary_inactive_slabs_since_reclamation_count());
}

TEST(GlobalHeap, VmBootstrapSwitchesDefaultThreadToFreshSlab)
{
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope active_thread(thread);
    ValidityCell *object = thread->make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable);
    EXPECT_EQ(ValidityCellDependencyMutability::Mutable,
              object->dependency_mutability());
    SlabAllocator *slab =
        context.vm().get_refcounted_global_heap().slab_for_object_unlocked(
            object);

    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(1u, slab->count_valid_objects_slow());
}

TEST(GlobalHeap, DedicatedLargeRawAllocationHasEpochPin)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);

    EXPECT_EQ(1u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->count_valid_objects_slow());
    EXPECT_EQ(2u, local_heap.epoch_slab_count());
    EXPECT_EQ(LargeAllocationSize,
              local_heap.dedicated_large_bytes_since_reclamation_count());
}

TEST(GlobalHeap, NonAlignedDedicatedAllocationReservesRoundedExtent)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);
    size_t allocation_size = LargeAllocationSize + 8;

    char *memory = local_heap.allocate(allocation_size).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);
    size_t rounded_size = (allocation_size + value_ptr_granularity - 1) &
                          ~(value_ptr_granularity - 1);

    EXPECT_GE(static_cast<size_t>(slab->end() - memory), rounded_size);
}

TEST(GlobalHeap, DedicatedLargeAbandonedAllocationReleasesAfterEpochFinish)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    ASSERT_TRUE(heap.has_slab_for_address_for_testing(memory));

    finish_epoch_and_release_empty_slabs(local_heap, heap);

    EXPECT_FALSE(heap.has_slab_for_address_for_testing(memory));
    EXPECT_EQ(1u, local_heap.epoch_slab_count());
    EXPECT_EQ(0u, local_heap.dedicated_large_bytes_since_reclamation_count());
}

TEST(GlobalHeap, EmptyOrdinarySlabIsCachedAndReused)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    char *first = nullptr;
    char *second = nullptr;

    {
        ThreadLocalHeap local_heap(&heap);
        first = local_heap.allocate(sizeof(HeapObject)).memory;
    }

    EXPECT_FALSE(heap.has_slab_for_address_for_testing(first));
    EXPECT_EQ(1u, heap.empty_slab_cache_size_for_testing());

    {
        ThreadLocalHeap local_heap(&heap);
        second = local_heap.allocate(sizeof(HeapObject)).memory;
        EXPECT_TRUE(heap.has_slab_for_address_for_testing(second));
    }

    EXPECT_EQ(first, second);
}

TEST(GlobalHeap, EmptyCustomSizedOrdinarySlabIsCachedAndReused)
{
    constexpr size_t CustomSlabSize = SlabLookupGranuleSize;
    GlobalHeap heap = GlobalHeap::refcounted_heap(CustomSlabSize);
    char *first = nullptr;
    char *second = nullptr;

    {
        ThreadLocalHeap local_heap(&heap);
        first = local_heap.allocate(sizeof(HeapObject)).memory;
    }

    EXPECT_FALSE(heap.has_slab_for_address_for_testing(first));
    EXPECT_EQ(1u, heap.empty_slab_cache_size_for_testing());

    {
        ThreadLocalHeap local_heap(&heap);
        second = local_heap.allocate(sizeof(HeapObject)).memory;
        EXPECT_TRUE(heap.has_slab_for_address_for_testing(second));
    }

    EXPECT_EQ(first, second);
}

TEST(GlobalHeap, DedicatedLargeAbandonedAllocationIsNotCached)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(LargeAllocationSize).memory;
    finish_epoch_and_release_empty_slabs(local_heap, heap);

    EXPECT_FALSE(heap.has_slab_for_address_for_testing(memory));
    EXPECT_EQ(0u, heap.empty_slab_cache_size_for_testing());
}

TEST(GlobalHeap, ThreadLocalHeapAdoptsEpochStateByMove)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap parent(&heap);
    char *first;
    char *second;
    char *large;
    SlabAllocator *first_slab;
    SlabAllocator *second_slab;
    SlabAllocator *large_slab;

    {
        ThreadLocalHeap child(&heap);
        first = child.allocate(sizeof(HeapObject)).memory;
        first_slab = heap.slab_for_address_unlocked(first);
        child.switch_to_new_slabs();
        second = child.allocate(sizeof(HeapObject)).memory;
        second_slab = heap.slab_for_address_unlocked(second);
        large = child.allocate(LargeAllocationSize).memory;
        large_slab = heap.slab_for_address_unlocked(large);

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

    EXPECT_TRUE(heap.has_slab_for_address_for_testing(first));
    EXPECT_TRUE(heap.has_slab_for_address_for_testing(second));
    EXPECT_TRUE(heap.has_slab_for_address_for_testing(large));
    EXPECT_EQ(1u, first_slab->slab_pin_count());
    EXPECT_EQ(1u, second_slab->slab_pin_count());
    EXPECT_EQ(1u, large_slab->slab_pin_count());
}

TEST(GlobalHeap, OrdinarySlowPathRequestsSafepointAtEpochSlabLimit)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap(SlabLookupGranuleSize);
    bool safepoint_requested = false;
    ThreadLocalHeap local_heap(&heap, &safepoint_requested);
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

TEST(GlobalHeap, DedicatedLargeSlowPathRequestsSafepointAtByteLimit)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    bool safepoint_requested = false;
    ThreadLocalHeap local_heap(&heap, &safepoint_requested);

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

TEST(GlobalHeap, FailedOrdinaryConstructionLeavesActiveSlabUnmarked)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);
    EXPECT_EQ(2u, slab->slab_pin_count());
    EXPECT_EQ(0u, slab->count_valid_objects_slow());
}

TEST(GlobalHeap, SuccessfulConstructionMarksValidObject)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    ValidityCell *object =
        local_heap.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable);
    SlabAllocator *slab = heap.slab_for_object_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
    EXPECT_EQ(1u, slab->count_valid_objects_slow());
}

TEST(GlobalHeap, FailedConstructionDoesNotMarkValidObject)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);
    EXPECT_EQ(0u, slab->count_valid_objects_slow());
}

TEST(GlobalHeap, ConstructionUsesStorageMovementPolicyBeforePublication)
{
    auto check_policy = []<InitialMobilityPolicy policy>() {
        GlobalHeap heap =
            policy == InitialMobilityPolicy::NonMoving
                ? GlobalHeap::interned_heap(SlabLookupGranuleSize)
                : GlobalHeap::refcounted_heap(SlabLookupGranuleSize);
        ThreadLocalHeap local_heap(&heap);
        EXPECT_EQ(policy, heap.initial_mobility_policy());
        auto check = [&](HeapObject *object) {
            EXPECT_EQ(policy == InitialMobilityPolicy::NonMoving,
                      object->is_non_moving());
            EXPECT_EQ(HeapGenerationState::Old, object->generation_state());
            EXPECT_EQ(HeapLifecycleState::Normal, object->lifecycle_state());
            EXPECT_EQ(0, object->refcount());
            EXPECT_FALSE(object->is_forwarded());
            auto objects =
                valid_objects_in(heap.slab_for_object_unlocked(object));
            EXPECT_NE(objects.end(),
                      std::find(objects.begin(), objects.end(), object));
        };
        check(heap.make_global_internal_raw<ValidityCell, policy>(
            ValidityCellDependencyMutability::Mutable));
        auto value = heap.make_global_internal_value<Tuple, policy>(
            BootstrapObjectTag{}, 0);
        check(value.extract());
        SlabAllocator *first_slab = nullptr;
        SlabAllocator *last_slab = nullptr;
        // Enough small objects to cross a slab boundary on each storage policy.
        for(size_t idx = 0;
            idx < SlabLookupGranuleSize / value_ptr_granularity + 1; ++idx)
        {
            auto *object = local_heap.make<ValidityCell, policy>(
                ValidityCellDependencyMutability::Mutable);
            check(object);
            last_slab = heap.slab_for_object_unlocked(object);
            if(first_slab == nullptr)
            {
                first_slab = last_slab;
            }
        }
        EXPECT_NE(first_slab, last_slab);
        check(local_heap.make<Tuple, policy>(
            BootstrapObjectTag{}, LargeAllocationSize / sizeof(Value)));
        check(heap.make_global_internal_raw<Tuple, policy>(
            BootstrapObjectTag{}, LargeAllocationSize / sizeof(Value)));
    };
    check_policy.operator()<InitialMobilityPolicy::Movable>();
    check_policy.operator()<InitialMobilityPolicy::NonMoving>();
}

#ifndef NDEBUG
TEST(GlobalHeapDeathTest, RejectsConstructionPolicyThatDisagreesWithStorage)
{
    GlobalHeap managed = GlobalHeap::refcounted_heap();
    GlobalHeap interned = GlobalHeap::interned_heap();
    ThreadLocalHeap managed_local(&managed);
    ThreadLocalHeap interned_local(&interned);
    EXPECT_DEATH(
        (managed.make_global_internal_raw<ValidityCell,
                                          InitialMobilityPolicy::NonMoving>(
            ValidityCellDependencyMutability::Mutable)),
        "initial_mobility_policy");
    EXPECT_DEATH(
        (interned.make_global_internal_raw<ValidityCell,
                                           InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable)),
        "initial_mobility_policy");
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

TEST(GlobalHeap, ValidObjectIterationSkipsAbandonedBumpGaps)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    EXPECT_THROW(
        (local_heap.make<ThrowingHeapObject, InitialMobilityPolicy::Movable>()),
        std::runtime_error);
    ValidityCell *object =
        local_heap.make<ValidityCell, InitialMobilityPolicy::Movable>(
            ValidityCellDependencyMutability::Mutable);
    SlabAllocator *slab = heap.slab_for_object_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
}

TEST(GlobalHeap, DedicatedLargeObjectMarksOnlyBitZero)
{
    GlobalHeap heap = GlobalHeap::refcounted_heap();
    ThreadLocalHeap local_heap(&heap);

    Tuple *object = local_heap.make<Tuple, InitialMobilityPolicy::Movable>(
        BootstrapObjectTag{}, LargeAllocationSize / sizeof(Value));
    SlabAllocator *slab = heap.slab_for_object_unlocked(object);

    std::vector<HeapObject *> objects = valid_objects_in(slab);
    ASSERT_EQ(1u, objects.size());
    EXPECT_EQ(object, objects[0]);
    EXPECT_EQ(slab->first_object_slot(), reinterpret_cast<char *>(object));
    EXPECT_EQ(1u, slab->slab_pin_count());
}

TEST(GlobalHeap, InternedHeapTracksSlabPins)
{
    GlobalHeap heap = GlobalHeap::interned_heap();
    ThreadLocalHeap local_heap(&heap);

    char *memory = local_heap.allocate(sizeof(HeapObject)).memory;
    SlabAllocator *slab = heap.slab_for_address_unlocked(memory);

    EXPECT_EQ(2u, slab->slab_pin_count());
}
