#include "builtin_types/float.h"
#include "builtin_types/list.h"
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
}  // namespace
