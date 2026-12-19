#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/weak_reference.h"
#include "gc/remembered_set.h"
#include "memory/root.h"
#include "native_handle_test_helpers.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

namespace
{
    using namespace cl;

    class VMMinorCollection : public testing::Test
    {
    protected:
        test::VmTestContext context;
        VirtualMachine &vm = context.vm();
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active{thread};
        StackHeapRoot<List> old{thread, thread->make_object_raw<List>()};

        void SetUp() override
        {
            vm.set_allocation_budget_for_testing(0);
            ASSERT_TRUE(context.collect_at_safepoint());
        }

        // The rooted old list distinguishes a minor from a coalesced full.
        bool collect_minor()
        {
            auto *before = old.get();
            vm.request_collection(CollectionKind::Minor);
            return context.run_file(L"42\n") == Value::from_smi(42) &&
                   !vm.safepoint_requests().pending() && old.get() == before;
        }
    };

    TEST_F(VMMinorCollection, RepairsAliasesAndCyclesAcrossRepeatedStores)
    {
        old->append(thread, Value::None());
        old->append(thread, Value::None());
        ASSERT_TRUE(context.collect_at_safepoint());
        // Compare two successive minors with the same graph under a full.
        for(int round = 0; round < 3; ++round)
        {
            // Only the promoted list backing points into this young cycle.
            auto *child = thread->make_object_raw<List>();
            child->append(thread, Value::from_oop(child));
            child->append(thread, Value::from_oop(old.get()));
            child->append(thread, Value::from_smi(round));
            old->set_item_unchecked(thread, 0, Value::from_oop(child));
            old->set_item_unchecked(thread, 1, Value::from_oop(child));
            if(round < 2)
                ASSERT_TRUE(collect_minor());
            else
                ASSERT_TRUE(context.collect_at_safepoint());

            Value value = old->item_unchecked(0);
            EXPECT_EQ(value, old->item_unchecked(1));
            auto *copy = value.get_ptr<List>();
            ASSERT_NE(child, copy);
            EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
            EXPECT_EQ(value, copy->item_unchecked(0));
            EXPECT_EQ(Value::from_oop(old.get()), copy->item_unchecked(1));
            EXPECT_EQ(Value::from_smi(round), copy->item_unchecked(2));
        }
    }

    TEST_F(VMMinorCollection, ScansRetiredThreadRecordsAndNursery)
    {
        auto *departing = vm.make_new_thread();
        auto &records = departing->remembered_set();
        auto *value = departing->make_object_raw<Float>(17.25);
        old->append(departing, Value::from_oop(value));
        ASSERT_FALSE(records.empty());
        vm.pop_thread_for_testing();
        ASSERT_TRUE(collect_minor());
        EXPECT_TRUE(records.empty());
        auto *copy = old->item_unchecked(0).get_ptr<Float>();
        ASSERT_NE(value, copy);
        EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
        EXPECT_EQ(17.25, copy->value());
    }

    TEST_F(VMMinorCollection, RepairsStableOverflowSlotsAndImmortalOwners)
    {
        test::NativeHandleRootRegion region(thread);
        auto handles = region.make_context();
        for(size_t i = 0; i < native_handle_detail::frame_handle_cell_count - 1;
            ++i)
            (void)allocate_handle(&handles, Value::None());
        auto *chunk = handles.current_chunk;
        ASSERT_NE(nullptr, chunk);
        ASSERT_TRUE(collect_minor());
        ASSERT_EQ(HeapGenerationState::Old, chunk->generation_state());

        auto *value = thread->make_object_raw<Float>(2.5);
        auto handle = allocate_handle(&handles, Value::from_oop(value));
        StackHeapRoot<List> immortal(thread,
                                     vm.make_immortal_object_raw<List>());
        auto *other = thread->make_object_raw<Float>(42.0);
        immortal->append(thread, Value::from_oop(other));
        ASSERT_EQ(HeapGenerationState::OldRemembered,
                  immortal->generation_state());
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(HeapGenerationState::Old, chunk->generation_state());
        auto *copy = resolve_handle(handle).get_ptr<Float>();
        ASSERT_NE(value, copy);
        EXPECT_EQ(2.5, copy->value());
        EXPECT_EQ(HeapGenerationState::Old, immortal->generation_state());
        auto *other_copy = immortal->item_unchecked(0).get_ptr<Float>();
        ASSERT_NE(other, other_copy);
        EXPECT_EQ(42.0, other_copy->value());
    }

    TEST_F(VMMinorCollection, RepairsYoungWeakTargetsAndDefersOldDeathToFull)
    {
        StackHeapRoot<Instance> target(
            thread, thread->make_internal_raw<Instance>(vm.object_class()));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(target.get()));
        auto *dead = thread->make_internal_raw<Instance>(vm.object_class());
        StackHeapRoot<WeakReference> weak_only(
            thread, thread->make_object_raw<WeakReference>(dead));
        // A remembered weak slot also needs late repair before set reset.
        StackHeapRoot<WeakReference> immortal(
            thread, vm.make_immortal_object_raw<WeakReference>(dead));
        auto *before = target.get();
        ASSERT_TRUE(collect_minor());
        ASSERT_NE(before, target.get());
        EXPECT_EQ(Value::from_oop(target.get()), ref->dereference());
        EXPECT_EQ(Value::None(), weak_only->dereference());
        EXPECT_EQ(Value::None(), immortal->dereference());
        EXPECT_EQ(HeapGenerationState::Old, immortal->generation_state());

        Value promoted = ref->dereference();
        target = nullptr;
        ASSERT_TRUE(collect_minor());
        EXPECT_EQ(promoted, ref->dereference());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::None(), ref->dereference());
    }

    TEST_F(VMMinorCollection, WeaklyReachableOldOwnerRetainsYoungChild)
    {
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, vm.get_or_create_interned_string_value(L"Owner"), 1,
            vm.object_class(), NativeLayoutId::Instance);
        auto name = vm.get_or_create_interned_string_value(L"child");
        StackHeapRoot<Instance> owner(thread,
                                      thread->make_internal_raw<Instance>(cls));
        ASSERT_TRUE(owner->add_own_property(thread, name, Value::None()));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(owner.get()));
        ASSERT_TRUE(collect_minor());
        auto *child = thread->make_object_raw<Float>(3.5);
        ASSERT_TRUE(owner
                        ->set_existing_own_property(thread, name,
                                                    Value::from_oop(child))
                        .value());
        owner = nullptr;

        ASSERT_TRUE(collect_minor());
        ASSERT_FALSE(ref->dereference().is_none());
        auto *retained = ref->dereference().get_ptr<Instance>();
        auto *copy = retained->get_own_property(name).get_ptr<Float>();
        ASSERT_NE(child, copy);
        EXPECT_EQ(3.5, copy->value());
        EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::None(), ref->dereference());
    }

    TEST_F(VMMinorCollection, MinorPreservesStablePressureAcrossCursorRebuilds)
    {
        StackHeapRoot<CodeObject> code(thread, context.compile_file(L"42\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        for(int live_threads: {1, 2})
        {
            auto *other = vm.make_new_thread();
            vm.set_allocation_budget_for_testing(2 * DefaultSlabSize);
            // The new thread's first stable slot acquires a fresh slab.
            (void)other->make_internal_raw<HandleChunk>();
            if(live_threads == 1)
                vm.pop_thread_for_testing();

            auto *before = old.get();
            for(int i = 0; i < 2; ++i)
            {
                vm.request_collection(CollectionKind::Minor);
                ASSERT_EQ(Value::from_smi(42),
                          thread->run_clovervm_code_object(code.get()));
                ASSERT_EQ(before, old.get());
                ASSERT_FALSE(vm.safepoint_requests().pending());
            }

            // A second stable slab crosses only if the first charge survived.
            auto *fresh = vm.make_new_thread();
            ASSERT_FALSE(vm.safepoint_requests().pending());
            (void)fresh->make_internal_raw<HandleChunk>();
            ASSERT_TRUE(vm.safepoint_requests().requested(
                SafepointAction::AllocationPressure));
            ASSERT_EQ(Value::from_smi(42),
                      thread->run_clovervm_code_object(code.get()));
            EXPECT_NE(before, old.get());
            EXPECT_FALSE(vm.safepoint_requests().pending());
        }
    }

    TEST_F(VMMinorCollection, NurseryPressureEscalatesThenRestarts)
    {
        StackHeapRoot<CodeObject> code(thread, context.compile_file(L"42\n"));
        ASSERT_TRUE(context.collect_at_safepoint());
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        const auto &stats = vm.collection_statistics();
        auto initial = stats.total.count;
        for(unsigned i = 0; i < 10; ++i)
        {
            auto *before = old.get();
            thread->young_heap_for_testing().allocate(DefaultSlabSize);
            ASSERT_TRUE(vm.safepoint_requests().pending());
            ASSERT_EQ(Value::from_smi(42),
                      thread->run_clovervm_code_object(code.get()));
            ASSERT_EQ(initial + i + 1, stats.total.count);
            EXPECT_EQ(i == 8 ? CollectionKind::Full : CollectionKind::Minor,
                      stats.latest->kind);
            EXPECT_EQ(i == 8, before != old.get());
            EXPECT_FALSE(vm.safepoint_requests().pending());
        }
    }

    TEST_F(VMMinorCollection, StablePressureOverridesExplicitMinor)
    {
        auto *before = old.get();
        vm.request_collection(CollectionKind::Minor);
        auto *other = vm.make_new_thread();
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        (void)other->make_internal_raw<HandleChunk>();
        ASSERT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        EXPECT_NE(before, old.get());
        EXPECT_FALSE(vm.safepoint_requests().pending());
    }

    TEST_F(VMMinorCollection, OnlyFullSweepReusesStableSlots)
    {
        // Use a separate heap so the dead chunk is the first reusable hole.
        auto *allocator = vm.make_new_thread();
        StackHeapRoot<HandleChunk> live(
            thread, allocator->make_internal_raw<HandleChunk>());
        auto *dead = allocator->make_internal_raw<HandleChunk>();
        ASSERT_TRUE(collect_minor());
        StackHeapRoot<HandleChunk> next(
            thread, allocator->make_internal_raw<HandleChunk>());
        EXPECT_NE(dead, next.get());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(dead, allocator->make_internal_raw<HandleChunk>());
    }
}  // namespace
