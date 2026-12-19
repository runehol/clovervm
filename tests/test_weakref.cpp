#include "builtin_types/weak_reference.h"
#include "gc_test_helpers.h"
#include "memory/root.h"
#include "test_helpers.h"
#include <gtest/gtest.h>

namespace
{
    using namespace cl;

    TEST(WeakRef, FullCollectionForwardsBothEndsIndependently)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        Value instance =
            context.run_file(L"class Target:\n    pass\nTarget()\n");
        ASSERT_TRUE(has_native_layout<Instance>(instance));
        StackHeapRoot<Instance> target(thread, native_cast<Instance>(instance));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(target.get()));
        // A live target must not retain an unrooted reference.
        auto *dead_ref = thread->make_object_raw<WeakReference>(target.get());
        auto *old_ref = ref.get();
        auto *old_target = target.get();
        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_EQ(nullptr, test::trace_survivor(marks, dead_ref));
            EXPECT_NE(old_ref, ref.get());
            EXPECT_NE(old_target, target.get());
            EXPECT_EQ(test::trace_survivor(marks, old_ref), ref.get());
            EXPECT_EQ(test::trace_survivor(marks, old_target), target.get());
        }));
        ASSERT_EQ(Value::from_oop(target.get()), ref->dereference());

        // Inspect the old source before reclamation to distinguish a dead
        // target from a live copy whose weak slot was incorrectly cleared.
        auto *victim = target.get();
        target = nullptr;
        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_EQ(nullptr, test::trace_survivor(marks, victim));
            EXPECT_EQ(Value::None(), ref->dereference());
        }));
    }
}  // namespace
