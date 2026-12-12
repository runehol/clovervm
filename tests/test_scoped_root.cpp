#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "gc/clover_heap_adapter.h"
#include "memory/heap_reclamation.h"
#include "memory/root.h"
#include "memory/scoped_root.h"
#include "memory/slab_allocator.h"
#include "memory/slab_pool.h"
#include "object_model/owned.h"
#include "object_model/validity_cell.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

using namespace cl;

static_assert(!std::is_copy_constructible_v<ScopedRoot>);
static_assert(!std::is_copy_assignable_v<ScopedRoot>);
static_assert(!std::is_move_constructible_v<ScopedRoot>);
static_assert(!std::is_move_assignable_v<ScopedRoot>);
static_assert(!std::is_constructible_v<Root<Value>, Value>);
static_assert(!std::is_copy_constructible_v<Root<Value>>);
static_assert(!std::is_copy_assignable_v<Root<Value>>);
static_assert(!std::is_move_constructible_v<Root<Value>>);
static_assert(!std::is_move_assignable_v<Root<Value>>);

namespace
{
    std::vector<HeapObject *> native_roots(const ThreadState &thread)
    {
        std::vector<HeapObject *> roots;
        thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
            roots.push_back(slot.load_pointer());
        });
        return roots;
    }
}  // namespace

TEST(Root, TypedAssignmentAndDestruction)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    auto first = thread.make_object_value<Float>(1);
    auto second = thread.make_object_value<Float>(2);
    {
        Root<TValue<Float>> root(&thread, first);
        EXPECT_EQ(first.extract(), root.extract());
        EXPECT_EQ(test::expected_refcount(1), first.extract()->refcount());
        root = second;
        EXPECT_EQ(second.raw_value(), root.raw_value());
        EXPECT_EQ(0, first.extract()->refcount());
        EXPECT_EQ(test::expected_refcount(1), second.extract()->refcount());
        if constexpr(UseTracingGC)
            EXPECT_EQ((std::vector<HeapObject *>{second.extract()}),
                      native_roots(thread));
        else
            EXPECT_TRUE(native_roots(thread).empty());
    }
    EXPECT_EQ(0, second.extract()->refcount());
    EXPECT_TRUE(native_roots(thread).empty());
}

TEST(Root, OptionalAssignmentPreservesRegistrationOrderAcrossEarlyReturn)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    auto first = thread.make_object_value<Float>(1);
    auto second = thread.make_object_value<Float>(2);
    using MaybeFloat = Optional<TValue<Float>>;
    Root<MaybeFloat> outer(&thread, MaybeFloat::none());
    EXPECT_TRUE(outer.value().is_none());
    auto enter = [&] {
        Root<Value> inner(&thread, second.raw_value());
        outer = MaybeFloat::some(first);
        EXPECT_EQ(second.raw_value(), inner.value());
        if constexpr(UseTracingGC)
            EXPECT_EQ(
                (std::vector<HeapObject *>{second.extract(), first.extract()}),
                native_roots(thread));
        if(outer.value().has_value())
            return;
        FAIL();
    };
    enter();
    EXPECT_EQ(first.extract(), outer.value().value().extract());
    EXPECT_EQ(0, second.extract()->refcount());
    if constexpr(UseTracingGC)
        EXPECT_EQ((std::vector<HeapObject *>{first.extract()}),
                  native_roots(thread));
    outer = MaybeFloat::none();
    EXPECT_TRUE(outer.value().is_none());
    EXPECT_EQ(0, first.extract()->refcount());
}

#if CLOVER_USE_TRACING_GC
TEST(Root, ReadsRewrittenSlotWithoutAnActiveThread)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    auto first = thread.make_object_value<Float>(1);
    auto second = thread.make_object_value<Float>(2);
    ThreadState::NoActiveThreadScope inactive;
    Root<TValue<Float>> root(&thread, first);
    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        ASSERT_EQ(first.extract(), slot.load_pointer());
        slot.rewrite_pointer(second.extract());
    });
    EXPECT_EQ(second.extract(), root.extract());
    EXPECT_EQ(second.extract(), root.value().extract());
    EXPECT_EQ(second.raw_value(), root.raw_value());
}
#endif

TEST(ScopedRoot, NestedScopesRestorePreviousChain)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    auto first = context.vm().get_or_create_interned_string_value(L"first");
    auto second = context.vm().get_or_create_interned_string_value(L"second");
    Value outer = first.raw_value();
    Value inner = second.raw_value();
    EXPECT_TRUE(native_roots(thread).empty());
    {
        ScopedRoot root(thread, HeapReferenceSlot(&outer));
        EXPECT_EQ((std::vector<HeapObject *>{first.extract()}),
                  native_roots(thread));
        {
            ScopedRoot nested(thread, HeapReferenceSlot(&inner));
            EXPECT_EQ(
                (std::vector<HeapObject *>{second.extract(), first.extract()}),
                native_roots(thread));
        }
        EXPECT_EQ((std::vector<HeapObject *>{first.extract()}),
                  native_roots(thread));
    }
    EXPECT_TRUE(native_roots(thread).empty());
}

TEST(ScopedRoot, EarlyReturnRestoresChainIndependentlyOfActiveThread)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    Value cell = Value::None();
    ScopedRoot outer(thread, HeapReferenceSlot(&cell));
    auto enter = [&] {
        ThreadState::NoActiveThreadScope no_active_thread;
        Value temporary = Value::from_smi(1);
        ScopedRoot inner(thread, HeapReferenceSlot(&temporary));
        EXPECT_EQ(2u, native_roots(thread).size());
        return;
    };
    enter();
    EXPECT_EQ(1u, native_roots(thread).size());
}

TEST(ScopedRoot, ThreadChainsAreIndependent)
{
    test::VmTestContext first;
    test::VmTestContext second;
    Value cell = Value::None();
    {
        ScopedRoot first_root(*first.thread(), HeapReferenceSlot(&cell));
        EXPECT_EQ(1u, native_roots(*first.thread()).size());
        EXPECT_TRUE(native_roots(*second.thread()).empty());
        {
            ScopedRoot second_root(*second.thread(), HeapReferenceSlot(&cell));
            EXPECT_EQ(1u, native_roots(*first.thread()).size());
            EXPECT_EQ(1u, native_roots(*second.thread()).size());
        }
        EXPECT_EQ(1u, native_roots(*first.thread()).size());
        EXPECT_TRUE(native_roots(*second.thread()).empty());
    }
    EXPECT_TRUE(native_roots(*first.thread()).empty());
}

TEST(ScopedRoot, ReadsCurrentCellAndAcceptsInlineAndNullValues)
{
    test::VmTestContext context;
    Value value = Value::from_smi(42);
    HeapObject *pointer = nullptr;
    ScopedRoot value_root(*context.thread(), HeapReferenceSlot(&value));
    ScopedRoot pointer_root(*context.thread(), HeapReferenceSlot(&pointer));
    EXPECT_EQ((std::vector<HeapObject *>{nullptr, nullptr}),
              native_roots(*context.thread()));
    EXPECT_EQ(Value::from_smi(42), value);
    EXPECT_EQ(nullptr, pointer);

    auto string = context.vm().get_or_create_interned_string_value(L"now-live");
    value = string.raw_value();
    EXPECT_EQ((std::vector<HeapObject *>{nullptr, string.extract()}),
              native_roots(*context.thread()));
}

TEST(ScopedRoot, RewritesEveryAliasedCellWithoutOwnershipChanges)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    Owned<TValue<Float>> original(thread.make_object_value<Float>(1));
    Owned<TValue<Float>> replacement(thread.make_object_value<Float>(2));
    Value value = original.raw_value();
    Float *pointer = original.extract();
    Owned<TValue<Float>> owner(original.value());
    ScopedRoot value_root(thread, HeapReferenceSlot(&value));
    ScopedRoot pointer_root(thread, HeapReferenceSlot(&pointer));
    ScopedRoot owner_root(thread, HeapReferenceSlot(&owner));
    int32_t original_refcount = original.extract()->refcount();
    int32_t replacement_refcount = replacement.extract()->refcount();
    size_t zct_size = thread.zero_count_table_size();

    size_t visits = 0;
    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        EXPECT_EQ(original.extract(), slot.load_pointer());
        slot.rewrite_pointer(replacement.extract());
        ++visits;
    });
    EXPECT_EQ(3u, visits);
    EXPECT_EQ(replacement.raw_value(), value);
    EXPECT_EQ(replacement.extract(), pointer);
    EXPECT_EQ(replacement.extract(), owner.extract());
    EXPECT_EQ(original_refcount, original.extract()->refcount());
    EXPECT_EQ(replacement_refcount, replacement.extract()->refcount());
    EXPECT_EQ(zct_size, thread.zero_count_table_size());

    ReclamationRootSet roots;
    collect_reclamation_roots_from_thread(roots, thread);
    EXPECT_TRUE(roots.contains(replacement.extract()));
    EXPECT_FALSE(roots.contains(original.extract()));

    // These are unrelated objects, not a real relocation. Restore ownership
    // before the Owned cell's destructor performs ordinary RC cleanup.
    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        slot.rewrite_pointer(original.extract());
    });
    EXPECT_EQ(original.raw_value(), value);
    EXPECT_EQ(original.extract(), pointer);
    EXPECT_EQ(original.extract(), owner.extract());
}

TEST(ScopedRoot, ReclamationProtectsOnlyCurrentlyRegisteredReferents)
{
    if constexpr(cl::UseTracingGC)
        GTEST_SKIP() << "Requires deferred reference counting";

    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    // Measure after bootstrap temporaries discovered in the first epoch clear.
    context.vm().run_heap_reclamation();
    context.vm().run_heap_reclamation();
    SlabPool &heap = context.vm().get_slab_pool();
    uint64_t baseline = heap.count_valid_objects_in_tracked_bump_slabs_slow();
    ValidityCell *object = thread.make_internal_raw<ValidityCell>(
        ValidityCellDependencyMutability::Mutable);
    Value cell;
    cell.as.ptr = object;
    thread.add_to_zero_count_table_if_needed(object);
    ASSERT_EQ(0, object->refcount());
    ASSERT_EQ(baseline + 1,
              heap.count_valid_objects_in_tracked_bump_slabs_slow());
    {
        ScopedRoot root(thread, HeapReferenceSlot(&cell));
        ReclamationRootSet roots;
        collect_reclamation_roots_from_thread(roots, thread);
        EXPECT_TRUE(roots.contains(object));
        context.vm().run_heap_reclamation();
        EXPECT_EQ(baseline + 1,
                  heap.count_valid_objects_in_tracked_bump_slabs_slow());
        EXPECT_EQ(0, object->refcount());
        EXPECT_TRUE(thread.zero_count_table_contains_for_testing(object));
    }

    ReclamationRootSet roots;
    collect_reclamation_roots_from_thread(roots, thread);
    EXPECT_FALSE(roots.contains(object));
    context.vm().run_heap_reclamation();
    EXPECT_EQ(baseline, heap.count_valid_objects_in_tracked_bump_slabs_slow());
    EXPECT_FALSE(thread.zero_count_table_contains_for_testing(object));
}

TEST(ScopedRoot, SafepointTraceTracksRegistrationLifetime)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    CodeObject *code = context.compile_file(L"42\n");
    ASSERT_NE(nullptr, code);
    Owned<TValue<CodeObject>> program(TValue<CodeObject>::from_oop(code));

    List *list = thread.make_object_raw<List>();
    Value child = thread.make_object_value<Float>(19.25).raw_value();
    list->append(child);
    Value cell = Value::from_oop(list);

    List *unrooted_list = thread.make_object_raw<List>();
    Value unrooted_child = thread.make_object_value<Float>(31.5).raw_value();
    unrooted_list->append(unrooted_child);
    ASSERT_EQ(0, list->refcount());
    ASSERT_EQ(0, unrooted_list->refcount());

    struct TraceExpectation
    {
        HeapObject *list;
        HeapObject *child;
        bool registered;
        HeapObject *unrooted_list = nullptr;
        HeapObject *unrooted_child = nullptr;
        unsigned polls = 0;
    };
    auto check_at_poll = [&]([[maybe_unused]] TraceExpectation &expected) {
#if CLOVER_USE_TRACING_GC
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &marks) {
                auto &state = *static_cast<TraceExpectation *>(opaque);
                ++state.polls;
                auto *slab = SlabAllocator::from_object(state.list);
                ASSERT_TRUE(slab->is_participating_in_collection());
                EXPECT_EQ(state.registered,
                          slab->stable_is_marked(
                              reinterpret_cast<const char *>(state.list)));
                EXPECT_EQ(state.registered, marks.is_marked(state.list));
                EXPECT_EQ(state.registered, marks.is_marked(state.child));
                if(state.unrooted_list != nullptr)
                {
                    EXPECT_FALSE(marks.is_marked(state.unrooted_list));
                    EXPECT_FALSE(marks.is_marked(state.unrooted_child));
                }
            },
            &expected);
#endif
        vm.safepoint_requests().request_poll_for_testing();
        Value result = thread.run_clovervm_code_object(program.extract());
        EXPECT_EQ(Value::from_smi(42), result);
#if CLOVER_USE_TRACING_GC
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_GT(expected.polls, 0u);
        EXPECT_FALSE(SlabAllocator::from_object(expected.list)
                         ->is_participating_in_collection());
#endif
    };

    {
        ScopedRoot root(thread, HeapReferenceSlot(&cell));
        TraceExpectation registered{list, child.as.ptr, true, unrooted_list,
                                    unrooted_child.as.ptr};
        check_at_poll(registered);
        ASSERT_EQ(!cl::UseTracingGC,
                  thread.zero_count_table_contains_for_testing(list));
        EXPECT_EQ(Value::from_oop(list), cell);
        ASSERT_EQ(1u, list->size());
        EXPECT_EQ(child, list->item_unchecked(0));
    }

    TraceExpectation unregistered{list, child.as.ptr, false};
    check_at_poll(unregistered);
}
