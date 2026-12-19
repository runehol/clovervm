#include "builtin_types/tuple.h"
#include "builtin_types/weak_reference.h"
#include "gc_test_helpers.h"
#include "memory/root.h"
#include "object_model/function.h"
#include "test_helpers.h"
#include <gtest/gtest.h>

namespace
{
    using namespace cl;

    TEST(WeakRef, FullCollectionMovesBothEndsAndClearsAfterLastAlias)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        // Only return the graph to the test. No module binding retains a
        // target.
        Value graph = context.run_file(LR"(
from weakref import ref
class Target:
    def __hash__(self):
        return 37

def make():
    a = Target()
    r = ref(a)
    assert hash(r) == 37
    return (r, ref(a), a, ref(a))

def check_dead(r, s):
    assert r() is None and s() is None
    assert r == r and r != s and not (r == s)
    assert hash(r) == 37
    try:
        hash(s)
    except TypeError:
        return True
    return False

make() + (check_dead,)
)");
        ASSERT_TRUE(has_native_layout<Tuple>(graph));
        auto *tuple = native_cast<Tuple>(graph);
        StackRoot<> r(thread, tuple->item_unchecked(0));
        StackRoot<> s(thread, tuple->item_unchecked(1));
        StackRoot<TValue<Function>> check(
            thread,
            TValue<Function>::from_value_assumed(tuple->item_unchecked(4)));
        StackRoot<> target(thread, tuple->item_unchecked(2));
        {
            StackRoot<> alias(thread, target.value());
            auto *dead_ref = tuple->item_unchecked(3).as.ptr;
            auto *old_ref = r.value().as.ptr;
            auto *old_target = target.value().as.ptr;
            target = Value::None();
            ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
                EXPECT_EQ(nullptr, test::trace_survivor(marks, dead_ref));
                EXPECT_NE(old_ref, r.value().as.ptr);
                EXPECT_NE(old_target, alias.value().as.ptr);
                EXPECT_EQ(test::trace_survivor(marks, old_ref),
                          r.value().as.ptr);
                EXPECT_EQ(test::trace_survivor(marks, old_target),
                          alias.value().as.ptr);
            }));
            for(int i = 0; i < 2; ++i)
            {
                EXPECT_EQ(alias.value(),
                          thread->call_value_positional(r.value(), nullptr, 0));
                EXPECT_EQ(alias.value(),
                          thread->call_value_positional(s.value(), nullptr, 0));
                ASSERT_TRUE(context.collect_at_safepoint());
            }
        }
        auto *victim =
            native_cast<WeakReference>(r.value())->dereference().as.ptr;
        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_EQ(nullptr, test::trace_survivor(marks, victim));
        }));
        EXPECT_EQ(Value::True(), thread->call_clovervm_function(
                                     check.value(), r.value(), s.value()));
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::True(), thread->call_clovervm_function(
                                     check.value(), r.value(), s.value()));
    }

    TEST(WeakRef, FullCollectionClearsUnreachableCycles)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackRoot<> refs(thread, context.run_file(LR"(
from weakref import ref
class Node:
    pass

def make():
    a = Node()
    a.next = a
    b = Node()
    c = Node()
    b.next = c
    c.next = b
    return (ref(a), ref(b), ref(c))

make()
)"));
        ASSERT_TRUE(has_native_layout<Tuple>(refs.value()));
        ASSERT_TRUE(context.collect_at_safepoint());
        for(size_t i = 0; i < 3; ++i)
        {
            Value ref = native_cast<Tuple>(refs.value())->item_unchecked(i);
            EXPECT_EQ(Value::None(),
                      thread->call_value_positional(ref, nullptr, 0));
        }
    }
}  // namespace
