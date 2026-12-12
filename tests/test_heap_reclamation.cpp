#include "native_handle_test_helpers.h"
#include "test_helpers.h"

#include "builtin_types/dict.h"
#include "builtin_types/module_object.h"
#include "memory/heap_reclamation.h"
#include "memory/slab_pool.h"
#include "object_model/shape.h"

#include <gtest/gtest.h>

namespace cl
{

    TEST(HeapReclamation, CachedGeneralDictShapeSurvivesWithoutInstances)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Shape *general_shape = context.vm().exact_dict_general_shape();

        {
            Owned<TValue<Dict>> dict(thread->make_object_value<Dict>());
            ASSERT_FALSE(
                dict.value()
                    .extract()
                    ->set_item(thread, Value::from_smi(1), Value::None())
                    .has_exception());
            ASSERT_EQ(general_shape, dict.value().extract()->get_shape());
        }
        context.vm().safepoint_requests().request(SafepointAction::Collection);
        ASSERT_FALSE(context.run_file(L"pass\n").is_exception_marker());

        ASSERT_TRUE(
            context.vm().get_slab_pool().contains_active_address_for_testing(
                general_shape));
        EXPECT_TRUE(general_shape->is_non_moving());
        EXPECT_NE(HeapLifecycleState::Dead, general_shape->lifecycle_state());
        EXPECT_EQ(general_shape, thread->get_exact_dict_general_shape());
        EXPECT_EQ(context.vm().dict_class(), general_shape->get_class());
        EXPECT_GE(
            general_shape->lookup_descriptor_index(
                context.vm().get_or_create_interned_string_value(L"__class__")),
            0);

        Owned<TValue<Dict>> dict(thread->make_object_value<Dict>());
        ASSERT_FALSE(dict.value()
                         .extract()
                         ->set_item(thread, Value::from_smi(2), Value::None())
                         .has_exception());
        EXPECT_EQ(general_shape, dict.value().extract()->get_shape());
        EXPECT_NE(HeapLifecycleState::Dead, general_shape->lifecycle_state());
    }

    TEST(HeapReclamation, RootCollectionIncludesFrameSlotRoot)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        String *string = thread->make_object_raw<String>(L"root");
        test::NativeHandleRootRegion region(thread);
        Value *slot = region.make_context().handle_chunk_next;
        *slot = Value::from_oop(string);

        ReclamationRootSet roots;
        collect_reclamation_roots_from_thread(roots, *thread);

        EXPECT_TRUE(roots.contains(string));
    }

    TEST(HeapReclamation, RootCollectionIncludesAccumulatorRoot)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        String *string = thread->make_object_raw<String>(L"accumulator");
        PublishedFrameState record =
            PublishedFrameState::idle(thread->clover_frame_sentinel());
        record.accumulator_or_not_present = Value::from_oop(string);
        thread->publish_safepoint(record);

        ReclamationRootSet roots;
        collect_reclamation_roots_from_thread(roots, *thread);

        EXPECT_TRUE(roots.contains(string));
    }

    TEST(HeapReclamation, RootCollectionIncludesActiveCodeObjectRoot)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"<active-code>");
        ModuleObject *module = context.make_test_module_object(
            name, context.vm().global_builtins_module().raw_value());
        CodeObject *code = thread->make_object_raw<CodeObject>(
            nullptr, TValue<ModuleObject>::from_oop(module), nullptr, name);
        PublishedFrameState record =
            PublishedFrameState::idle(thread->clover_frame_sentinel());
        record.active_code_object_or_not_present = Value::from_oop(code);
        thread->publish_safepoint(record);

        ReclamationRootSet roots;
        collect_reclamation_roots_from_thread(roots, *thread);

        EXPECT_TRUE(roots.contains(code));
    }

    TEST(HeapReclamation, RootCollectionDoesNotDereferenceJunk)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value junk;
        junk.as.integer = 0x1010;
        test::NativeHandleRootRegion region(thread);
        Value *slot = region.make_context().handle_chunk_next;
        *slot = junk;

        ReclamationRootSet roots;
        collect_reclamation_roots_from_thread(roots, *thread);

        EXPECT_TRUE(roots.contains(reinterpret_cast<HeapObject *>(0x1010)));
    }

}  // namespace cl
