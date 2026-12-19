#include "builtin_types/float.h"
#include "builtin_types/weak_reference.h"
#include "gc/graph_marker.h"
#include "gc/remembered_set.h"
#include "gc/remembered_set_verifier.h"
#include "memory/bump_heap.h"
#include "memory/heap_construction.h"
#include "memory/root.h"
#include "memory/slab_pool.h"
#include "object_model/vm_array_backing.h"
#include "test_helpers.h"

#include <bit>
#include <gtest/gtest.h>

namespace
{
    using namespace cl;
    using namespace cl::gc;

    TEST(RememberedSetVerifierDeathTest, ChecksMembershipBeforeFullReset)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackHeapRoot<ValueArrayBacking> root(
            thread, thread->make_internal_raw<ValueArrayBacking>(1u));
        root.get()->elements[0] = Value::None();
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_EQ(root.get()->generation_state(), HeapGenerationState::Old);

        EXPECT_DEATH(
            {
                root.get()->set_generation_state(
                    HeapGenerationState::OldRemembered);
                context.collect_at_safepoint();
            },
            "missing remembered entry for ValueArrayBacking .*OldRemembered");

        EXPECT_DEATH(
            {
                root.get()->elements[0] = std::bit_cast<Value>(
                    thread->make_internal_raw<RawArrayBacking>(1u));
                context.collect_at_safepoint();
            },
            "unremembered strong edge from ValueArrayBacking "
            ".*Old.*RawArrayBacking .*Young");
    }

    TEST(RememberedSetVerifierDeathTest, VisitsWeakTargetsWithoutRepair)
    {
        test::VmTestContext context;
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        ASSERT_TRUE(context.collect_at_safepoint());
        auto *target =
            thread->make_internal_raw<Instance>(context.vm().object_class());
        auto *ref =
            context.vm().make_immortal_object_raw<WeakReference>(target);
        StackHeapRoot<WeakReference> root(thread, ref);
        ASSERT_EQ(ref->generation_state(), HeapGenerationState::OldRemembered);
        EXPECT_DEATH(
            {
                ref->set_generation_state(HeapGenerationState::Old);
                context.collect_at_safepoint();
            },
            "unremembered weak edge from WeakReference .*Old.*Instance "
            ".*Young");

        RememberedSetVerifier verifier;
        context.vm().visit_remembered_sets([&](const RememberedSet &set) {
            verifier.add_remembered_set(set);
        });
        GraphMarker marker(verifier);
        marker.add_root_object(ref);
        marker.drain();
        EXPECT_FALSE(verifier.try_mark(target));
        EXPECT_EQ(ref->dereference().as.ptr, target);
        EXPECT_EQ(target->generation_state(), HeapGenerationState::Young);
        EXPECT_EQ(ref->generation_state(), HeapGenerationState::OldRemembered);
    }

    TEST(RememberedSetVerifierDeathTest, ChecksStrongStoresBehindWeakEdges)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, vm.get_or_create_interned_string_value(L"Target"), 2,
            vm.object_class(), NativeLayoutId::Instance);
        StackHeapRoot<Instance> target(
            thread, thread->make_internal_raw<Instance>(cls));
        StackHeapRoot<WeakReference> ref(
            thread, thread->make_object_raw<WeakReference>(target.get()));
        auto child = vm.get_or_create_interned_string_value(L"child");
        auto back = vm.get_or_create_interned_string_value(L"back");
        ASSERT_TRUE(target->add_own_property(thread, child, Value::None()));
        ASSERT_TRUE(
            target->add_own_property(thread, back, Value::from_oop(ref.get())));
        ASSERT_TRUE(context.collect_at_safepoint());

        // The only path to the old owner now crosses a weak edge. The
        // owner's strong back edge must not restart the verifier's walk.
        auto *owner = target.get();
        target = nullptr;
        ASSERT_EQ(Value::from_oop(owner), ref->dereference());
        ASSERT_EQ(HeapGenerationState::Old, owner->generation_state());
        ASSERT_EQ(2u, owner->property_slot_count());
        auto young = thread->make_object_value<Float>(1.5);
        EXPECT_DEATH(
            {
                // Deliberately bypass the barrier on the first inline slot.
                owner->inline_slot_base()[0] = young.raw_value();
                context.collect_at_safepoint();
            },
            "unremembered strong edge from Instance .*Old.*Float .*Young");

        ASSERT_TRUE(
            owner->set_existing_own_property(thread, child, young.raw_value())
                .value());
        EXPECT_EQ(HeapGenerationState::OldRemembered,
                  owner->generation_state());
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_EQ(Value::None(), ref->dereference());
    }

    TEST(RememberedSetVerifierTest, SharedCycleAndConservativeRecords)
    {
        SlabPool pool;
        BumpHeap heap(pool, value_collectible_ptr_tag);
        auto *first = construct_object<ValueArrayBacking>(heap, 2u);
        auto *second = construct_object<ValueArrayBacking>(heap, 1u);
        auto *young = construct_object<ValueArrayBacking>(heap, 1u);
        auto *unused = construct_object<ValueArrayBacking>(heap, 1u);
        first->set_generation_state(HeapGenerationState::Old);
        second->set_generation_state(HeapGenerationState::Old);
        unused->set_generation_state(HeapGenerationState::Old);
        young->set_generation_state(HeapGenerationState::Young);

        RememberedSet a;
        RememberedSet b;
        a.record_store(first, young);
        first->elements[0] = first->elements[1] = std::bit_cast<Value>(young);
        young->elements[0] = std::bit_cast<Value>(second);
        b.record_store(second, young);
        second->elements[0] = std::bit_cast<Value>(young);
        second->elements[0] = std::bit_cast<Value>(first);
        unused->elements[0] = Value::None();
        b.record_unremembered_owner(unused);

        RememberedSetVerifier verifier;
        verifier.add_remembered_set(a);
        verifier.add_remembered_set(b);
        GraphMarker marker(verifier);
        marker.add_root_object(first);
        marker.drain();
        EXPECT_FALSE(verifier.try_mark(second));
        EXPECT_TRUE(verifier.try_mark(unused));
        EXPECT_EQ(HeapReferenceSlot(&first->elements[0]).load_pointer(), young);
        EXPECT_EQ(HeapReferenceSlot(&first->elements[1]).load_pointer(), young);
        EXPECT_EQ(HeapReferenceSlot(&young->elements[0]).load_pointer(),
                  second);
        EXPECT_EQ(HeapReferenceSlot(&second->elements[0]).load_pointer(),
                  first);
        EXPECT_EQ(first->generation_state(),
                  HeapGenerationState::OldRemembered);
        EXPECT_EQ(second->generation_state(),
                  HeapGenerationState::OldRemembered);
        EXPECT_EQ(young->generation_state(), HeapGenerationState::Young);
        EXPECT_FALSE(a.empty());
        EXPECT_FALSE(b.empty());
        a.reset();
        b.reset();
    }
}  // namespace
