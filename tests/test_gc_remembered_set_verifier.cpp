#include "builtin_types/weak_reference.h"
#include "gc/remembered_set.h"
#include "gc/remembered_set_verifier.h"
#include "gc/strong_marker.h"
#include "memory/bump_heap.h"
#include "memory/heap_construction.h"
#include "memory/root.h"
#include "memory/slab_pool.h"
#include "object_model/vm_array_backing.h"
#include "test_helpers.h"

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
        StackHeapRoot<HeapPtrArrayBacking> root(
            thread, thread->make_internal_raw<HeapPtrArrayBacking>(1u));
        root.get()->elements[0] = nullptr;
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_EQ(root.get()->generation_state(), HeapGenerationState::Old);

        EXPECT_DEATH(
            {
                root.get()->set_generation_state(
                    HeapGenerationState::OldRemembered);
                context.collect_at_safepoint();
            },
            "missing remembered entry for HeapPtrArrayBacking .*OldRemembered");

        EXPECT_DEATH(
            {
                root.get()->elements[0] =
                    thread->make_internal_raw<RawArrayBacking>(1u);
                context.collect_at_safepoint();
            },
            "unremembered strong edge from HeapPtrArrayBacking "
            ".*Old.*RawArrayBacking .*Young");
    }

    TEST(RememberedSetVerifierDeathTest,
         InspectsWeakTargetsWithoutTracingOrRepair)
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
        StrongMarker marker(verifier);
        marker.add_root_object(ref);
        marker.drain();
        EXPECT_TRUE(verifier.try_mark(target));
        EXPECT_EQ(ref->dereference().as.ptr, target);
        EXPECT_EQ(target->generation_state(), HeapGenerationState::Young);
        EXPECT_EQ(ref->generation_state(), HeapGenerationState::OldRemembered);
    }

    TEST(RememberedSetVerifierTest, SharedCycleAndConservativeRecords)
    {
        SlabPool pool;
        BumpHeap heap(pool, value_collectible_ptr_tag);
        auto *first = construct_object<HeapPtrArrayBacking>(heap, 2u);
        auto *second = construct_object<HeapPtrArrayBacking>(heap, 1u);
        auto *young = construct_object<HeapPtrArrayBacking>(heap, 1u);
        auto *unused = construct_object<HeapPtrArrayBacking>(heap, 1u);
        first->set_generation_state(HeapGenerationState::Old);
        second->set_generation_state(HeapGenerationState::Old);
        unused->set_generation_state(HeapGenerationState::Old);
        young->set_generation_state(HeapGenerationState::Young);

        RememberedSet a;
        RememberedSet b;
        a.record_store(first, young);
        first->elements[0] = first->elements[1] = young;
        young->elements[0] = second;
        b.record_store(second, young);
        second->elements[0] = young;
        second->elements[0] = first;
        unused->elements[0] = nullptr;
        b.record_unremembered_owner(unused);

        RememberedSetVerifier verifier;
        verifier.add_remembered_set(a);
        verifier.add_remembered_set(b);
        StrongMarker marker(verifier);
        marker.add_root_object(first);
        marker.drain();
        EXPECT_FALSE(verifier.try_mark(second));
        EXPECT_TRUE(verifier.try_mark(unused));
        EXPECT_EQ(first->elements[0], young);
        EXPECT_EQ(first->elements[1], young);
        EXPECT_EQ(young->elements[0], second);
        EXPECT_EQ(second->elements[0], first);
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
