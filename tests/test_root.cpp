#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "gc/clover_heap_adapter.h"
#include "gc_test_helpers.h"
#include "memory/native_root_slots.h"
#include "memory/root.h"
#include "memory/root_policy.h"
#include "memory/slab_allocator.h"
#include "memory/slab_pool.h"
#include "object_model/member.h"
#include "object_model/validity_cell.h"
#include "test_helpers.h"
#include "thread_roots.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

using namespace cl;

static_assert(!std::is_constructible_v<StackRoot<Value>, Value>);

namespace
{
    template <typename T>
    concept FixedRegistration =
        !std::is_copy_constructible_v<T> && !std::is_move_constructible_v<T> &&
        !std::is_copy_assignable_v<T> && !std::is_move_assignable_v<T>;

    template <typename T>
    concept CopyableView =
        std::is_copy_constructible_v<T> && !std::is_copy_assignable_v<T> &&
        !std::is_move_assignable_v<T>;

    template <typename T>
    concept Extractable = requires(const T &root) { root.extract(); };

    template <typename T, typename Initial>
    concept DirectAllocation = requires(ThreadState *thread, Initial initial) {
        new T(thread, initial);
    };

    template <template <typename...> class Wrapper, typename... Args>
    concept AcceptsTypes = requires { typename Wrapper<Args...>; };

    static_assert(!AcceptsTypes<Root, Value> &&
                  !AcceptsTypes<HeapRoot, HeapObject>);
    static_assert(!AcceptsTypes<root_detail::RegisteredBorrowedStorage> &&
                  !AcceptsTypes<root_detail::UnregisteredBorrowedStorage>);
    static_assert(!AcceptsTypes<StackRoot, Float *> &&
                  !AcceptsTypes<StackHeapRoot, Value>);

    static_assert(FixedRegistration<StackRoot<>> &&
                  FixedRegistration<StackHeapRoot<>>);
    static_assert(FixedRegistration<RegisteredRoot<>> &&
                  FixedRegistration<RegisteredHeapRoot<>>);
    static_assert(FixedRegistration<RegisteredBorrowedRoot<>> &&
                  FixedRegistration<RegisteredBorrowedHeapRoot<>>);
    template <typename T>
    concept CanBorrow = requires(T &&root) { std::forward<T>(root).borrow(); };

    static_assert(CanBorrow<StackRoot<> &>);
    static_assert(!CanBorrow<StackRoot<>> && !CanBorrow<const StackRoot<> &>);
    static_assert(!CanBorrow<RegisteredRoot<>> &&
                  !CanBorrow<RegisteredBorrowedRoot<>>);
    static_assert(!std::is_constructible_v<Borrowed<TValue<Float>>, Value *>);
    static_assert(!std::is_constructible_v<Borrowed<>, std::nullptr_t>);
    static_assert(sizeof(Borrowed<TValue<Float>>) == sizeof(Value *));
    static_assert(CopyableView<Borrowed<>> && CopyableView<BorrowedHeap<>>);
    using FloatView = Borrowed<TValue<Float>>;
    template <typename T>
    concept CanUnwrap = requires(const T &view) { view.unwrap(); };
    static_assert(CanUnwrap<Borrowed<Optional<TValue<Float>>>>);
    static_assert(!CanUnwrap<FloatView> && !CanUnwrap<Borrowed<>> &&
                  !CanUnwrap<Borrowed<Expected<TValue<Float>>>> &&
                  !CanUnwrap<StackRoot<Optional<TValue<Float>>>>);
    template <typename T>
    concept CanWiden = requires(const T &view) {
        { view.raw_borrow() } -> std::same_as<Borrowed<>>;
    };
    static_assert(CanWiden<FloatView> && CanWiden<Borrowed<>>);
    static_assert(!std::is_convertible_v<FloatView, Borrowed<>>);
    static_assert(!CanWiden<StackRoot<TValue<Float>>> &&
                  !CanWiden<RegisteredRoot<>> &&
                  !CanWiden<BorrowedHeap<Float>>);
    static_assert(!CanWiden<Borrowed<Optional<TValue<Float>>>> &&
                  !CanWiden<Borrowed<Expected<TValue<Float>>>>);
    static_assert(!std::is_assignable_v<FloatView &, TValue<Float>>);
    static_assert(!std::is_assignable_v<Borrowed<> &, Value>);
    static_assert(!std::is_assignable_v<BorrowedHeap<Float> &, Float *>);
    static_assert(!std::is_assignable_v<BorrowedHeap<Float> &, HeapPtr<Float>>);
    static_assert(!std::is_assignable_v<BorrowedHeap<Float> &, std::nullptr_t>);
    static_assert(CanBorrow<Member<Value> &> &&
                  CanBorrow<const Member<Value> &>);
    static_assert(!CanBorrow<Member<Value>> && !CanBorrow<const Member<Value>>);
    static_assert(!std::is_assignable_v<FloatView &, Value>);
    static_assert(!std::is_assignable_v<FloatView &, TValue<SMI>>);
    static_assert(!IsValueLikeConcept<FloatView>);
    static_assert(!Extractable<StackRoot<>> &&
                  Extractable<StackRoot<TValue<Float>>>);
    static_assert(!DirectAllocation<StackRoot<>, Value> &&
                  DirectAllocation<RegisteredRoot<>, Value>);
    static_assert(!DirectAllocation<StackHeapRoot<>, HeapObject *> &&
                  DirectAllocation<RegisteredHeapRoot<>, HeapObject *>);
    static_assert(!std::is_constructible_v<StackRoot<>, ThreadState *>);
    static_assert(!std::is_constructible_v<Borrowed<>, ThreadState *, Value *>);
    static_assert(!std::is_constructible_v<BorrowedHeap<>, Float **>);
    static_assert(
        !std::is_constructible_v<RegisteredBorrowedRoot<TValue<Float>>,
                                 ThreadState *, Value *>);
    static_assert(!std::is_constructible_v<RegisteredBorrowedHeapRoot<Float>,
                                           ThreadState *, std::nullptr_t>);
    static_assert(sizeof(StackRoot<>) == sizeof(root_detail::StackOwned));
    static_assert(sizeof(RegisteredHeapRoot<>) ==
                  sizeof(root_detail::RegisteredOwned));
    static_assert(sizeof(BorrowedHeap<>) == sizeof(HeapObject *));

    std::vector<HeapObject *> native_roots(const ThreadState &thread)
    {
        std::vector<HeapObject *> roots;
        thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
            roots.push_back(slot.load_pointer());
        });
        return roots;
    }

    using root_detail::RegisteredBorrowedStorage;
    using root_detail::RegisteredOwned;
    using root_detail::StackOwned;
    using root_detail::UnregisteredBorrowedStorage;

    static_assert(sizeof(root_detail::Cell) == sizeof(uint64_t));
    static_assert(sizeof(StackOwned) == 3 * sizeof(void *));
    static_assert(sizeof(RegisteredOwned) == 2 * sizeof(void *));
    static_assert(sizeof(RegisteredBorrowedStorage<Value>) ==
                  2 * sizeof(void *));
    static_assert(sizeof(UnregisteredBorrowedStorage<Float *>) ==
                  sizeof(void *));
    static_assert(std::is_same_v<
                  decltype(std::declval<RegisteredBorrowedStorage<Float *> &>()
                               .heap_slot()),
                  Float *&>);
    static_assert(
        !std::is_constructible_v<RegisteredBorrowedStorage<HeapObject *>,
                                 ThreadState *, Float **>);
    static_assert(!std::is_constructible_v<
                  UnregisteredBorrowedStorage<TValue<Float>>, Value *>);
    static_assert(!std::is_move_constructible_v<StackOwned>);
    static_assert(!std::is_move_constructible_v<RegisteredOwned>);
    static_assert(
        !std::is_move_constructible_v<RegisteredBorrowedStorage<Value>>);
}  // namespace

TEST(RootPolicy, MixedStackAndRegisteredSlots)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    {
        StackOwned value(thread, Value::from_smi(42));
        EXPECT_EQ(Value::from_smi(42), value.value_slot());
        value.value_slot() = second.raw_value();
        {
            StackOwned heap(thread, nullptr);
            EXPECT_EQ(nullptr, heap.heap_slot());
            heap.heap_slot() = first.extract();
            EXPECT_EQ(
                (std::vector<HeapObject *>{first.extract(), second.extract()}),
                native_roots(*thread));
            Value external = first.raw_value();
            RegisteredBorrowedRoot<> registered(thread, &external);
            thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
                if(slot.load_pointer() == first.extract())
                    slot.rewrite_pointer(second.extract());
            });
            EXPECT_EQ(second.extract(), heap.heap_slot());
            EXPECT_EQ(second.raw_value(), external);
        }
        EXPECT_EQ((std::vector<HeapObject *>{second.extract()}),
                  native_roots(*thread));
    }
    EXPECT_TRUE(native_roots(*thread).empty());
}

TEST(RootPolicy, RegistrationCountsFollowTheCell)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    Float *slot = first.extract();
    UnregisteredBorrowedStorage<Float *> view(&slot);
    EXPECT_TRUE(native_roots(*thread).empty());
    {
        std::optional<RegisteredBorrowedStorage<Float *>> outer(std::in_place,
                                                                thread, &slot);
        slot = second.extract();
        RegisteredBorrowedStorage<Float *> inner(thread, &slot);
        EXPECT_EQ((std::vector<HeapObject *>{second.extract()}),
                  native_roots(*thread));
        outer.reset();
        EXPECT_EQ(1u, native_roots(*thread).size());
        thread->visit_native_root_slots([&](HeapReferenceSlot ref) {
            ref.rewrite_pointer(first.extract());
        });
        EXPECT_EQ(first.extract(), inner.heap_slot());
        EXPECT_EQ(first.extract(), view.heap_slot());
    }
    EXPECT_TRUE(native_roots(*thread).empty());
}

TEST(RootPolicy, IndependentSlotsSurviveMapGrowthAndArbitraryRemoval)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    std::optional<RegisteredOwned> owner(std::in_place, thread, Value::None());
    owner->value_slot() = first.raw_value();
    RegisteredOwned heap(thread, nullptr);
    heap.heap_slot() = first.extract();
    std::array<std::optional<RegisteredOwned>, 128> more;
    for(auto &root: more)
        root.emplace(thread, first.raw_value());
    EXPECT_EQ(more.size() + 2, native_roots(*thread).size());
    thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
        ASSERT_EQ(first.extract(), slot.load_pointer());
        slot.rewrite_pointer(second.extract());
    });
    EXPECT_EQ(second.raw_value(), owner->value_slot());
    EXPECT_EQ(second.extract(), heap.heap_slot());
    owner.reset();
    for(auto &root: more)
    {
        EXPECT_EQ(second.raw_value(), root->value_slot());
        root.reset();
    }
    EXPECT_EQ((std::vector<HeapObject *>{second.extract()}),
              native_roots(*thread));
}

TEST(RootPolicy, TypedValueBorrowingAndPerThreadInventories)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto *other = context.vm().make_new_thread();
    auto value = thread->make_object_value<Float>(1);
    auto replacement = thread->make_object_value<Float>(2);
    RegisteredBorrowedStorage<TValue<Float>> registration(thread, &value);
    {
        UnregisteredBorrowedStorage<TValue<Float>> view(&value);
        value = replacement;
        EXPECT_EQ(replacement, view.value_slot());
        EXPECT_EQ(replacement, registration.value_slot());
        EXPECT_TRUE(native_roots(*other).empty());
        RegisteredOwned other_root(other, Value::None());
        StackOwned other_stack(other, nullptr);
        EXPECT_EQ(2u, native_roots(*other).size());
        EXPECT_EQ((std::vector<HeapObject *>{replacement.extract()}),
                  native_roots(*thread));
    }
    context.vm().pop_thread_for_testing();
    EXPECT_EQ(1u, native_roots(*thread).size());
}

#ifndef NDEBUG
TEST(RootPolicy, RejectsOutOfOrderPopAndOutstandingRegistrations)
{
    test::VmTestContext context;
    auto *thread = context.vm().make_new_thread();
    {
        std::optional<StackOwned> outer(std::in_place, thread, Value::None());
        StackOwned inner(thread, nullptr);
        EXPECT_DEATH(outer.reset(), "stack_roots_");
        EXPECT_DEATH(context.vm().pop_thread_for_testing(),
                     "native_roots_empty");
    }
    {
        RegisteredOwned registered(thread, nullptr);
        EXPECT_DEATH(context.vm().pop_thread_for_testing(),
                     "native_roots_empty");
    }
    context.vm().pop_thread_for_testing();
}
#endif

TEST(Root, BorrowedCopiesObserveExternalWritesWithoutRegistering)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    auto cell = first;
    Borrowed<TValue<Float>> view(&cell);
    auto copy = view;
    cell = second;
    EXPECT_EQ(second, copy.value());
    EXPECT_EQ(second, *view);
    EXPECT_EQ(second.extract(), view.extract());
    Float *pointer = nullptr;
    BorrowedHeap<Float> heap(&pointer);
    auto heap_copy = heap;
    pointer = first.extract();
    EXPECT_EQ(first.extract(), heap_copy.get());
    EXPECT_EQ(first.extract(), heap.get());
    EXPECT_TRUE(native_roots(*thread).empty());
}

TEST(Root, MemberBorrowObservesStoresAndCollectorRewrites)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    Member<TValue<Float>> member(first);
    auto view = std::as_const(member).borrow();
    static_assert(std::same_as<decltype(view), FloatView>);
    auto raw = view.raw_borrow();
    EXPECT_EQ(first, view.value());
    member = second;
    EXPECT_EQ(second, view.value());
    EXPECT_EQ(second.raw_value(), raw.value());
    HeapReferenceSlot(&member).rewrite_pointer(first.extract());
    EXPECT_EQ(first, view.value());
    EXPECT_EQ(first.raw_value(), raw.value());
    EXPECT_TRUE(native_roots(*thread).empty());
}

TEST(Root, BorrowFollowsTheOriginalSlotAcrossRewrites)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    auto check = [&](auto &root) {
        auto view = root.borrow();
        static_assert(std::same_as<decltype(view), Borrowed<TValue<Float>>>);
        auto raw = view.raw_borrow();
        root = second;
        EXPECT_EQ(second, root.value());
        EXPECT_EQ(second.raw_value(), raw.value());
        size_t visits = 0;
        thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
            EXPECT_EQ(second.extract(), slot.load_pointer());
            slot.rewrite_pointer(first.extract());
            ++visits;
        });
        EXPECT_EQ(1u, visits);
        EXPECT_EQ(first, view.value());
        EXPECT_EQ(first.raw_value(), raw.value());
        EXPECT_EQ(first.raw_value(), raw.raw_borrow().value());
    };
    {
        StackRoot<TValue<Float>> root(thread, first);
        check(root);
    }
    {
        RegisteredRoot<TValue<Float>> root(thread, first);
        check(root);
    }
    {
        auto cell = first;
        RegisteredBorrowedRoot<TValue<Float>> root(thread, &cell);
        check(root);
        EXPECT_EQ(first, cell);
    }
    StackRoot<> value(thread, Value::None());
    Borrowed<> view = value.borrow();
    value = Value::from_smi(42);
    EXPECT_EQ(value.value(), view.value());
}

TEST(Root, NarrowedBorrowsShareTheOriginalRootAcrossRewrites)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    StackRoot<> owner(thread, first.raw_value());
    auto view = owner.borrow();
    auto checked = FloatView::from_value_checked(thread, view);
    auto custom = FloatView::from_value_or_raise(thread, view, L"TypeError",
                                                 L"expected float");
    ASSERT_TRUE(checked.has_value());
    ASSERT_TRUE(custom.has_value());
    auto assumed = FloatView::from_value_assumed(view);
    auto unchecked = FloatView::from_value_unchecked(view);

    owner = second.raw_value();
    EXPECT_EQ(second.raw_value(), owner.value());
    EXPECT_EQ(second, checked.value().value());
    size_t visits = 0;
    thread->visit_native_root_slots([&](HeapReferenceSlot slot) {
        EXPECT_EQ(second.extract(), slot.load_pointer());
        slot.rewrite_pointer(first.extract());
        ++visits;
    });
    EXPECT_EQ(1u, visits);
    EXPECT_EQ(first, checked.value().value());
    EXPECT_EQ(first, custom.value().value());
    EXPECT_EQ(first, assumed.value());
    EXPECT_EQ(first, unchecked.value());
}

TEST(Root, BorrowsExternalOptionalAndExpectedValueCells)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    using MaybeFloat = Optional<TValue<Float>>;
    auto cell = MaybeFloat::none();
    RegisteredBorrowedRoot<MaybeFloat> root(thread, &cell);
    auto view = root.borrow();
#ifndef NDEBUG
    EXPECT_DEATH((void)view.unwrap(), "has_value");
#endif
    root = MaybeFloat::some(first);
    {
        static_assert(std::same_as<decltype(view.unwrap()), FloatView>);
        Borrowed<TValue<Float>> present = view.unwrap();
        EXPECT_EQ(first, present.value());
        auto second = thread->make_object_value<Float>(2);
        root = MaybeFloat::some(second);
        EXPECT_EQ(second, present.value());
    }
    cell = MaybeFloat::none();
    EXPECT_TRUE(view.value().is_none());

    auto result = Expected<TValue<Float>>::ok(first);
    Borrowed<Expected<TValue<Float>>> result_view(&result);
    EXPECT_EQ(first, result_view.value().value());
}

TEST(Root, RegisteredAliasesAndValueConversions)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto first = thread->make_object_value<Float>(1);
    auto second = thread->make_object_value<Float>(2);
    RegisteredRoot<TValue<Float>> owned(thread, first);
    RegisteredBorrowedRoot<TValue<Float>> external(thread, &first);
    RegisteredBorrowedRoot<TValue<Float>> alias(thread, &first);
    EXPECT_EQ(2u, native_roots(*thread).size());
    external = second;
    TValue<Float> converted = alias;
    EXPECT_EQ(second, converted);
    EXPECT_NE(*owned, alias);
    owned = converted;
    EXPECT_EQ(owned, alias);
    StackRoot<Optional<TValue<Float>>> optional(thread);
    EXPECT_TRUE(optional.value().is_none());
    optional = Optional<TValue<Float>>::some(converted);
    EXPECT_EQ(second, optional.value().value());
}

TEST(Root, HeapPointerConversionsAndNullAssignment)
{
    test::VmTestContext context;
    auto *thread = context.thread();
    auto *object = thread->make_object_raw<Float>(3.5);
    StackHeapRoot<Float> stack(thread);
    EXPECT_EQ(stack, nullptr);
    stack = object;
    HeapPtr<Float> ptr = stack;
    RegisteredHeapRoot<Float> registered(thread, ptr);
    EXPECT_TRUE(registered);
    EXPECT_NE(registered, nullptr);
    EXPECT_EQ(3.5, registered->value());
    EXPECT_EQ(object, registered.extract());
    registered = nullptr;
    EXPECT_FALSE(registered);
    registered = ptr;
    EXPECT_EQ(object, registered.get());
    StackHeapRoot<> generic(thread, nullptr);
    generic = object;
    EXPECT_EQ(object, generic.get());
}

TEST(Root, TypedAssignmentAndDestruction)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    auto first = thread.make_object_value<Float>(1);
    auto second = thread.make_object_value<Float>(2);
    {
        StackRoot<TValue<Float>> root(&thread, first);
        EXPECT_EQ(first.extract(), root.extract());
        root = second;
        EXPECT_EQ(second.raw_value(), root.raw_value());
        EXPECT_EQ((std::vector<HeapObject *>{second.extract()}),
                  native_roots(thread));
    }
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
    StackRoot<MaybeFloat> outer(&thread, MaybeFloat::none());
    EXPECT_TRUE(outer.value().is_none());
    auto enter = [&] {
        StackRoot<Value> inner(&thread, second.raw_value());
        outer = MaybeFloat::some(first);
        EXPECT_EQ(second.raw_value(), inner.value());
        EXPECT_EQ(
            (std::vector<HeapObject *>{second.extract(), first.extract()}),
            native_roots(thread));
        if(outer.value().has_value())
            return;
        FAIL();
    };
    enter();
    EXPECT_EQ(first.extract(), outer.value().value().extract());
    EXPECT_EQ((std::vector<HeapObject *>{first.extract()}),
              native_roots(thread));
    outer = MaybeFloat::none();
    EXPECT_TRUE(outer.value().is_none());
}

TEST(Root, ReadsRewrittenSlotWithoutAnActiveThread)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    auto first = thread.make_object_value<Float>(1);
    auto second = thread.make_object_value<Float>(2);
    ThreadState::NoActiveThreadScope inactive;
    StackRoot<TValue<Float>> root(&thread, first);
    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        ASSERT_EQ(first.extract(), slot.load_pointer());
        slot.rewrite_pointer(second.extract());
    });
    EXPECT_EQ(second.extract(), root.extract());
    EXPECT_EQ(second.extract(), root.value().extract());
    EXPECT_EQ(second.raw_value(), root.raw_value());
}

TEST(Root, RewritesEveryAliasedCellWithoutOwnershipChanges)
{
    test::VmTestContext context;
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    TValue<Float> original(thread.make_object_value<Float>(1));
    TValue<Float> replacement(thread.make_object_value<Float>(2));
    Value value = original.raw_value();
    Float *pointer = original.extract();
    TValue<Float> owner(original);
    RegisteredBorrowedRoot<> value_root(&thread, &value);
    RegisteredBorrowedHeapRoot<Float> pointer_root(&thread, &pointer);
    RegisteredBorrowedRoot<TValue<Float>> owner_root(&thread, &owner);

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

    auto roots = cl::test::collect_thread_roots(thread);
    EXPECT_TRUE(roots.contains(replacement.extract()));
    EXPECT_FALSE(roots.contains(original.extract()));

    thread.visit_native_root_slots([&](HeapReferenceSlot slot) {
        slot.rewrite_pointer(original.extract());
    });
    EXPECT_EQ(original.raw_value(), value);
    EXPECT_EQ(original.extract(), pointer);
    EXPECT_EQ(original.extract(), owner.extract());
}

TEST(Root, SafepointTraceTracksRegistrationLifetime)
{
    test::VmTestContext context;
    VirtualMachine &vm = context.vm();
    ThreadState &thread = *context.thread();
    ThreadState::ActivationScope activation(&thread);
    CodeObject *code = context.compile_file(L"42\n");
    ASSERT_NE(nullptr, code);
    StackRoot<TValue<CodeObject>> program(&thread,
                                          TValue<CodeObject>::from_oop(code));

    List *list = thread.make_object_raw<List>();
    Value child = test::make_stable_test_code(thread).raw_value();
    list->append(&thread, child);
    Value cell = Value::from_oop(list);

    List *unrooted_list = thread.make_object_raw<List>();
    Value unrooted_child = test::make_stable_test_code(thread).raw_value();
    unrooted_list->append(&thread, unrooted_child);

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
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &marks) {
                auto &state = *static_cast<TraceExpectation *>(opaque);
                if(++state.polls != 1 && (!state.registered || !state.list))
                    return;
                if(!state.list->is_forwarded() && state.list->is_non_moving())
                {
                    auto *slab = SlabAllocator::from_object(state.list);
                    ASSERT_TRUE(slab->is_participating_in_collection());
                    EXPECT_EQ(state.registered,
                              slab->stable_is_marked(
                                  reinterpret_cast<const char *>(state.list)));
                }
                state.list = test::trace_survivor(marks, state.list);
                EXPECT_EQ(state.registered, state.list != nullptr);
                EXPECT_EQ(state.registered, marks.is_marked(state.child));
                if(state.polls == 1 && state.unrooted_list != nullptr)
                {
                    EXPECT_EQ(nullptr,
                              test::trace_survivor(marks, state.unrooted_list));
                    EXPECT_FALSE(marks.is_marked(state.unrooted_child));
                }
            },
            &expected);
        vm.safepoint_requests().request(cl::SafepointAction::Collection);
        Value result = thread.run_clovervm_code_object(program.extract());
        EXPECT_EQ(Value::from_smi(42), result);
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_GT(expected.polls, 0u);
        if(expected.list && expected.list->is_non_moving())
            EXPECT_FALSE(SlabAllocator::from_object(expected.list)
                             ->is_participating_in_collection());
    };

    {
        RegisteredBorrowedRoot<> root(&thread, &cell);
        TraceExpectation registered{list, child.as.ptr, true, unrooted_list,
                                    unrooted_child.as.ptr};
        check_at_poll(registered);
        ASSERT_NE(nullptr, registered.list);
        ASSERT_EQ(Value::from_oop(static_cast<List *>(registered.list)), cell);
        list = cell.get_ptr<List>();
        ASSERT_EQ(1u, list->size());
        EXPECT_EQ(child, list->item_unchecked(0));
    }

    TraceExpectation unregistered{list, child.as.ptr, false};
    check_at_poll(unregistered);
}
