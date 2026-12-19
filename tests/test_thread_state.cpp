#include "bytecode/code_object_builder.h"
#include "gc/collection_policy.h"
#include "gc_test_helpers.h"
#include "memory/root.h"
#include "test_helpers.h"

#include "api/extension_handle.h"
#include "builtin_types/bigint.h"
#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#if CLOVERVM_ENABLE_GENERATIONAL_GC
#include "gc/remembered_set.h"
#endif
#include "import_system/module_global.h"
#include "memory/safepoint_requests.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/property_storage.h"
#include "object_model/shape.h"
#include "object_model/shape_key.h"
#include "object_model/value_string.h"
#include "object_model/vm_array.h"
#include "object_model/vm_array_backing.h"
#include "runtime/exception_object.h"

#include <gtest/gtest.h>

#include <bit>
#include <chrono>
#include <thread>
#include <type_traits>

namespace cl
{
    static void expect_pending_exception(ThreadState *thread,
                                         const wchar_t *class_name)
    {
        ASSERT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        TValue<Exception> exception = thread->pending_exception_object();
        EXPECT_STREQ(class_name, exception.extract()
                                     ->get_shape()
                                     ->get_class()
                                     ->get_name()
                                     .extract()
                                     ->data);
    }

    struct TargetSafepointRecorder
    {
        CodeObject *target = nullptr;
        PublishedFrameState record;
        const StackRoot<TValue<Function>> *expected_function = nullptr;
        uint32_t pc_offset = 0;
    };

    static void record_target_safepoint_callback(
        void *context, ThreadState *, Value, Value *, CodeObject *code_object,
        uint32_t pc_offset, const PublishedFrameState &scan_record)
    {
        TargetSafepointRecorder *recorder =
            static_cast<TargetSafepointRecorder *>(context);
        if(code_object != recorder->target)
        {
            return;
        }
        recorder->pc_offset = pc_offset;
        recorder->record = scan_record;
        if(recorder->expected_function)
            EXPECT_EQ(recorder->expected_function->raw_value(),
                      scan_record.accumulator_or_not_present);
    }

    static void
    begin_recording_target_safepoints(test::VmTestContext &context,
                                      TargetSafepointRecorder *recorder,
                                      CodeObject *target)
    {
        recorder->target = target;
        recorder->record = PublishedFrameState::idle(
            context.thread()->clover_frame_sentinel());
        recorder->pc_offset = 0;
        context.vm().set_fire_every_safepoint_for_testing(true);
        context.vm().set_safepoint_callback_for_testing(
            record_target_safepoint_callback, recorder);
    }

    TEST(ThreadState, PendingExceptionStartsClear)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::None, thread->pending_exception_kind());
    }

    TEST(ThreadState, YoungHeapsOutliveTheirThreads)
    {
        VirtualMachine vm;
        auto &parent = vm.get_default_thread()->young_heap_for_testing();
        vm.clear_safepoint_request();
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        auto &child = vm.make_new_thread()->young_heap_for_testing();
        EXPECT_TRUE(vm.safepoint_requests().requested(
            SafepointAction::AllocationPressure));
        EXPECT_NE(&parent, &child);
        EXPECT_NE(&parent, &vm.old_heap_for_testing());
        EXPECT_NE(&child, &vm.old_heap_for_testing());
        char *slot = child.allocate(1);
        EXPECT_EQ(value_collectible_ptr_tag,
                  reinterpret_cast<uintptr_t>(slot) % value_ptr_granularity);
        vm.pop_thread_for_testing();
        ASSERT_TRUE(
            vm.get_slab_pool().contains_active_address_for_testing(slot));
        EXPECT_EQ(slot + value_ptr_granularity, child.allocate(1));
        EXPECT_NE(slot, parent.allocate(1));
    }

#if CLOVERVM_ENABLE_GENERATIONAL_GC
    TEST(ThreadState, RememberedSetsOutliveTheirThreads)
    {
        VirtualMachine vm;
        const auto *parent = &vm.get_default_thread()->remembered_set();
        const auto *child = &vm.make_new_thread()->remembered_set();
        EXPECT_NE(parent, child);
        vm.pop_thread_for_testing();

        std::vector<const gc::RememberedSet *> sets;
        vm.visit_remembered_sets(
            [&](const gc::RememberedSet &set) { sets.push_back(&set); });
        ASSERT_EQ(sets.size(), 3u);
        EXPECT_NE(sets[0], parent);
        EXPECT_NE(sets[0], child);
        EXPECT_EQ(sets[1], parent);
        EXPECT_EQ(sets[2], child);
        EXPECT_TRUE(sets[2]->empty());
    }

    TEST(ThreadState,
         PublicationRecordsOnlyNonMovingOwnersThatMayHaveYoungEdges)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        auto &records = thread->remembered_set();
        const gc::RememberedSet *immortals = nullptr;
        vm.visit_remembered_sets([&](const gc::RememberedSet &set) {
            if(&set != &records)
                immortals = &set;
        });
        ASSERT_NE(immortals, nullptr);
        ASSERT_FALSE(immortals->empty());
        ASSERT_TRUE(context.collect_at_safepoint());
        ASSERT_TRUE(immortals->empty());
        // Resuming the collection helper fills the entry adapter's call cache.
        auto *adapter = vm.clover_function_entry_adapter(thread, 0).value();
        auto expect_only_adapter = [&] {
            size_t count = 0;
            records.for_each_owner([&](HeapObject *owner) {
                EXPECT_EQ(owner, adapter);
                ++count;
            });
            EXPECT_EQ(count, 1u);
        };
        expect_only_adapter();

        auto *list = thread->make_object_raw<List>(thread, 3);
        EXPECT_EQ(list->size(), 3u);
        EXPECT_EQ(list->generation_state(), HeapGenerationState::Young);
        expect_only_adapter();
        {
            ThreadState::NoActiveThreadScope no_thread;
            auto *string =
                vm.get_or_create_interned_string_raw(L"publication-test");
            EXPECT_TRUE(string->is_non_moving());
            EXPECT_EQ(string->generation_state(), HeapGenerationState::Old);
            auto *number = vm.make_immortal_object_raw<Float>(1.25);
            auto *integer = vm.make_immortal_object_raw<BigInt>(
                UninitializedBigIntDigitsTag{}, size_t{0}, signum_t{0});
            EXPECT_EQ(number->generation_state(), HeapGenerationState::Old);
            EXPECT_EQ(integer->generation_state(), HeapGenerationState::Old);
            EXPECT_TRUE(immortals->empty());

            auto *chunk = vm.make_immortal_internal_raw<HandleChunk>();
            EXPECT_EQ(chunk->generation_state(),
                      HeapGenerationState::OldRemembered);
            size_t count = 0;
            immortals->for_each_owner([&](HeapObject *owner) {
                EXPECT_EQ(owner, chunk);
                ++count;
            });
            EXPECT_EQ(count, 1u);
        }

        StackHeapRoot<List> immortal(
            thread, vm.make_immortal_object_raw<List>(thread, 3));
        EXPECT_TRUE(immortal.get()->is_non_moving());
        EXPECT_EQ(immortal.get()->generation_state(),
                  HeapGenerationState::OldRemembered);
        expect_only_adapter();
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_TRUE(immortals->empty());
        EXPECT_EQ(immortal.get()->generation_state(), HeapGenerationState::Old);
        EXPECT_TRUE(immortal.get()->item_unchecked(0).is_not_present());
    }

    TEST(ThreadState, FullCollectionRetiresRememberedOwnersBeforeForwarding)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackHeapRoot<List> moving(thread, thread->make_object_raw<List>());
        ASSERT_TRUE(context.collect_at_safepoint());
        List *source = moving.get();
        ASSERT_EQ(source->generation_state(), HeapGenerationState::Old);

        // Isolate the two chunks in one size class with a single reusable hole.
        ThreadState *allocator = vm.make_new_thread();
        StackHeapRoot<HandleChunk> live(
            thread, allocator->make_internal_raw<HandleChunk>());
        HandleChunk *dead = allocator->make_internal_raw<HandleChunk>();
        auto &records = allocator->remembered_set();
        EXPECT_EQ(dead->generation_state(), HeapGenerationState::OldRemembered);
        EXPECT_EQ(live.get()->generation_state(),
                  HeapGenerationState::OldRemembered);
        ThreadState *retiring = vm.make_new_thread();
        retiring->remembered_set().record_unremembered_owner(source);
        vm.pop_thread_for_testing();

        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            EXPECT_TRUE(source->is_forwarded());
            EXPECT_EQ(source->generation_state(), HeapGenerationState::Old);
            EXPECT_EQ(source->forwarding_target(), moving.get());
            EXPECT_TRUE(marks.is_marked(live.get()));
            EXPECT_FALSE(marks.is_marked(dead));
            EXPECT_EQ(dead->generation_state(), HeapGenerationState::Old);
            vm.visit_remembered_sets(
                [](const gc::RememberedSet &set) { EXPECT_TRUE(set.empty()); });
        }));
        EXPECT_EQ(moving.get()->generation_state(), HeapGenerationState::Old);
        EXPECT_EQ(live.get()->generation_state(), HeapGenerationState::Old);

        HandleChunk *replacement = allocator->make_internal_raw<HandleChunk>();
        ASSERT_EQ(replacement, dead);
        List *young = thread->make_object_raw<List>();
        for(size_t i = 0; i < 2; ++i)
        {
            replacement->slots[i] = Value::from_oop(young);
            records.record_store(replacement, young);
        }
        size_t count = 0;
        records.for_each_owner([&](HeapObject *owner) {
            EXPECT_EQ(owner, replacement);
            ++count;
        });
        EXPECT_EQ(count, 1u);
        EXPECT_EQ(replacement->generation_state(),
                  HeapGenerationState::OldRemembered);
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_TRUE(records.empty());
    }

    TEST(ThreadState, ShutdownRetiresOutstandingRememberedOwners)
    {
        VirtualMachine vm;
        ThreadState *thread = vm.make_new_thread();
        auto *chunk = thread->make_internal_raw<HandleChunk>();
        EXPECT_EQ(chunk->generation_state(),
                  HeapGenerationState::OldRemembered);
        EXPECT_FALSE(thread->remembered_set().empty());
        vm.pop_thread_for_testing();
        // RememberedSet destruction asserts that shutdown emptied every set.
    }
#endif

#if CLOVERVM_ENABLE_GENERATIONAL_GC
    TEST(CollectionPolicy, StableChargesSurviveMinorsAndTakePrecedence)
    {
        SafepointRequests requests;
        gc::CollectionPolicy policy(requests);
        policy.set_allocation_budget_for_testing(100);
        for(int round = 0; round < 2; ++round)
        {
            policy.stable_pressure().account(99);
            policy.nursery_pressure().account(99);
            EXPECT_FALSE(requests.pending());
            policy.nursery_pressure().account(1);
            EXPECT_EQ(CollectionKind::Minor, policy.select(requests));
            requests.clear();
            policy.completed({CollectionKind::Minor});
            policy.nursery_pressure().account(99);
            EXPECT_FALSE(requests.pending());
            if(round == 0)
                policy.nursery_pressure().account(1);
            policy.stable_pressure().account(1);
            EXPECT_EQ(CollectionKind::Full, policy.select(requests));
            if(round == 1)
                policy.nursery_pressure().account(1);
            EXPECT_EQ(CollectionKind::Full, policy.select(requests));
            requests.clear();
            policy.completed({CollectionKind::Full});
        }
    }

    TEST(CollectionPolicy, OnlyPressureEscalatesAtMinorLimit)
    {
        SafepointRequests requests;
        gc::CollectionPolicy policy(requests);
        policy.set_allocation_budget_for_testing(1);
        for(unsigned i = 0; i < 8; ++i)
        {
            policy.nursery_pressure().account(1);
            EXPECT_EQ(CollectionKind::Minor, policy.select(requests));
            requests.clear();
            policy.completed({CollectionKind::Minor});
        }
        requests.request(SafepointAction::ExplicitMinorCollection);
        EXPECT_EQ(CollectionKind::Minor, policy.select(requests));
        policy.nursery_pressure().account(1);
        EXPECT_EQ(CollectionKind::Full, policy.select(requests));
        requests.clear();
        policy.completed({CollectionKind::Full});
        policy.nursery_pressure().account(1);
        EXPECT_EQ(CollectionKind::Minor, policy.select(requests));
    }
#else
    TEST(CollectionPolicy, SharedBudgetResetsOnlyAfterCollection)
    {
        SafepointRequests requests;
        gc::CollectionPolicy policy(requests);
        policy.set_allocation_budget_for_testing(100);
        policy.nursery_pressure().account(60);
        EXPECT_FALSE(requests.pending());
        requests.request_poll_for_testing();
        EXPECT_FALSE(policy.select(requests).has_value());
        requests.clear();

        policy.stable_pressure().account(40);
        EXPECT_TRUE(requests.requested(SafepointAction::AllocationPressure));
        EXPECT_EQ(CollectionKind::Full, policy.select(requests));
        policy.completed({CollectionKind::Full});
        requests.clear();

        policy.stable_pressure().account(99);
        EXPECT_FALSE(requests.pending());
        policy.nursery_pressure().account(1);
        EXPECT_EQ(CollectionKind::Full, policy.select(requests));
    }

#endif

    TEST(CollectionPolicy, AccumulatesIntervalsByCompletedKind)
    {
        using namespace std::chrono_literals;
        SafepointRequests requests;
        gc::CollectionPolicy policy(requests);
        const auto &stats = policy.statistics();
        EXPECT_FALSE(stats.latest);
        policy.completed({.kind = CollectionKind::Minor,
                          .young_allocated_bytes = 80,
                          .promoted_bytes = 16,
                          .mutator_duration = 30ns,
                          .collection_duration = 5ns});
        policy.completed({.kind = CollectionKind::Full,
                          .young_allocated_bytes = 48,
                          .stable_allocated_bytes = 64,
                          .promoted_bytes = 32,
                          .old_copied_bytes = 16,
                          .mutator_duration = 60ns,
                          .collection_duration = 15ns});
        EXPECT_EQ(2u, stats.total.count);
        EXPECT_EQ(128u, stats.total.young_allocated_bytes);
        EXPECT_EQ(64u, stats.total.stable_allocated_bytes);
        EXPECT_EQ(48u, stats.total.promoted_bytes);
        EXPECT_EQ(16u, stats.total.old_copied_bytes);
        EXPECT_EQ(90ns, stats.total.mutator_duration);
        EXPECT_EQ(20ns, stats.total.collection_duration);
        EXPECT_EQ(5ns, stats.minor.collection_duration);
        EXPECT_EQ(15ns, stats.full.collection_duration);
        ASSERT_TRUE(stats.latest);
        EXPECT_EQ(CollectionKind::Full, stats.latest->kind);
    }

    TEST(CollectionPolicy, FullOverridesNurseryPressureAndMinorInEitherOrder)
    {
        SafepointRequests requests;
        gc::CollectionPolicy policy(requests);
        constexpr SafepointAction reasons[] = {
            SafepointAction::ExplicitMinorCollection,
            SafepointAction::ExplicitFullCollection,
            SafepointAction::AllocationPressure};
        constexpr auto full = SafepointAction::ExplicitFullCollection;
        constexpr auto minor_result = CLOVERVM_ENABLE_GENERATIONAL_GC
                                          ? CollectionKind::Minor
                                          : CollectionKind::Full;
        for(auto first: reasons)
        {
            for(auto second: reasons)
            {
                requests.request(first);
                EXPECT_EQ(first == full ? CollectionKind::Full : minor_result,
                          policy.select(requests));
                requests.request(second);
                EXPECT_EQ(first != full && second != full
                              ? minor_result
                              : CollectionKind::Full,
                          policy.select(requests));
                EXPECT_TRUE(requests.requested(first));
                EXPECT_TRUE(requests.requested(second));
                requests.clear();
                EXPECT_FALSE(policy.select(requests).has_value());
            }
        }
    }

    TEST(ThreadState, ExplicitMinorSelectsNurseryOnlyInGenerationalBuilds)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        vm.set_allocation_budget_for_testing(0);
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        StackHeapRoot<List> survivor(thread, thread->make_object_raw<List>());
        ASSERT_TRUE(context.collect_at_safepoint());
        auto *old = survivor.get();
        ASSERT_EQ(HeapGenerationState::Old, old->generation_state());

        StackHeapRoot<List> young(thread, thread->make_object_raw<List>());
        auto *before = young.get();
        vm.request_collection(CollectionKind::Minor);
        EXPECT_TRUE(vm.safepoint_requests().requested(
            SafepointAction::ExplicitMinorCollection));
        EXPECT_FALSE(vm.safepoint_requests().requested(
            SafepointAction::ExplicitFullCollection));
        EXPECT_EQ(old, survivor.get());
        ASSERT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        EXPECT_NE(before, young.get());
        EXPECT_EQ(HeapGenerationState::Old, young->generation_state());
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_EQ(old, survivor.get());
#else
        EXPECT_NE(old, survivor.get());
#endif
        EXPECT_FALSE(vm.safepoint_requests().pending());

        auto *promoted = young.get();
        vm.request_collection(CollectionKind::Minor);
        ASSERT_TRUE(context.collect_at_safepoint());
        EXPECT_NE(promoted, young.get());
    }

    TEST(ThreadState, ExplicitCollectionRunsOnIntrinsicReturn)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        vm.set_allocation_budget_for_testing(SIZE_MAX);
        vm.clear_safepoint_request();
        struct Observations
        {
            ThreadState *thread;
            unsigned count = 0;
        } observations{context.thread()};
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &state = *static_cast<Observations *>(opaque);
                ++state.count;
                // A delayed poll on the enclosing function's return would
                // see 99.
                EXPECT_EQ(
                    Value::from_smi(0),
                    state.thread->published_frame().accumulator_or_not_present);
            },
            &observations);
        EXPECT_EQ(Value::from_smi(99), context.run_file(LR"(
import gc
gc.collect(-1)
gc.collect(generation=-(1 << 120))
99
)"));
        EXPECT_EQ(0u, observations.count);
        EXPECT_EQ(Value::from_smi(99), context.run_file(LR"(
import gc
gc.collect()
gc.collect(0)
gc.collect(generation=1 << 120)
99
)"));
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(3u, observations.count);
        EXPECT_FALSE(vm.safepoint_requests().pending());
    }

    TEST(ThreadState, PythonZeroCollectsOnlyYoungCyclesInGenerationalBuilds)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        vm.set_allocation_budget_for_testing(0);
        const auto &stats = vm.collection_statistics();
        auto initial = stats.total.count;
        auto result = context.run_file(LR"(
import gc
import weakref

class Node:
    pass

# Drop the temporary strong result of ref() when this frame returns.
def is_alive(ref):
    return ref() is not None

def promoted_cycle():
    node = Node()
    node.next = node
    ref = weakref.ref(node)
    gc.collect()
    assert ref() is node
    return ref

ref = promoted_cycle()
gc.collect(generation=0)
retained = is_alive(ref)
gc.collect(1)
assert ref() is None
1 if retained else 0
)");
        ASSERT_EQ(initial + 3, stats.total.count);
        EXPECT_EQ(CollectionKind::Full, stats.latest->kind);
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_EQ(1u, stats.minor.count);
        EXPECT_EQ(Value::from_smi(1), result);
#else
        EXPECT_EQ(0u, stats.minor.count);
        EXPECT_EQ(Value::from_smi(0), result);
#endif
    }

    TEST(ThreadState, RequestDuringCollectionSurvivesToNextPoll)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        vm.set_allocation_budget_for_testing(0);
        struct State
        {
            VirtualMachine &vm;
            unsigned calls = 0;
        } state{vm};
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const gc::CloverHeapAdapter &) {
                auto &state = *static_cast<State *>(opaque);
                EXPECT_FALSE(state.vm.safepoint_requests().pending());
                if(++state.calls == 1)
                    state.vm.request_collection(CollectionKind::Full);
            },
            &state);
        vm.request_collection(CollectionKind::Full);
        EXPECT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        EXPECT_EQ(Value::from_smi(42), context.run_file(L"42\n"));
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(2u, state.calls);
        EXPECT_FALSE(vm.safepoint_requests().pending());
    }

    TEST(ThreadState, OnlyMutatorHeapsChargeTheCollectionBudget)
    {
        VirtualMachine vm;
        vm.clear_safepoint_request();
        vm.set_allocation_budget_for_testing(1);
        char *old = vm.old_heap_for_testing().allocate(DefaultSlabSize);
        EXPECT_EQ(value_collectible_ptr_tag,
                  reinterpret_cast<uintptr_t>(old) % value_ptr_granularity);
        vm.make_immortal_internal_raw<RawArrayBacking>(DefaultSlabSize);
        EXPECT_FALSE(vm.safepoint_requests().pending());
        vm.get_default_thread()->young_heap_for_testing().allocate(
            DefaultSlabSize);
        EXPECT_TRUE(vm.safepoint_requests().requested(
            SafepointAction::AllocationPressure));
    }

    TEST(ThreadState, AllocationsOutliveTheirThread)
    {
        static_assert(!std::is_constructible_v<ThreadState, VirtualMachine *>);
        VirtualMachine vm;
        ThreadState *parent = vm.get_default_thread();
        ThreadState::ActivationScope active_parent(parent);
        CodeObject *first = test::make_stable_test_code(*parent).extract();
        CodeObject *second;
        String *text;
        RawArrayBacking *large;
        Shape *shape;
        {
            ThreadState *child = vm.make_new_thread();
            ThreadState::ActivationScope active_child(child);
            second = test::make_stable_test_code(*child).extract();
            text = child->make_object_raw<String>(L"stable");
            large = child->make_internal_raw<RawArrayBacking>(DefaultSlabSize);
            large->bytes[DefaultSlabSize - 1] = 42;
            shape = child->make_internal_raw<Shape>(
                TValue<ClassObject>::from_oop(vm.object_class()), 0, 0, 0,
                shape_flag(ShapeFlag::None), 0);
            shape->derive_transition(
                child, vm.get_or_create_interned_string_value(L"key"),
                ShapeTransitionVerb::Add);
        }
        vm.pop_thread_for_testing();

        auto &pool = vm.get_slab_pool();
        HeapObject *objects[] = {first, second, shape};
        for(auto *obj: objects)
        {
            ASSERT_TRUE(pool.contains_active_address_for_testing(obj));
            EXPECT_TRUE(heap_ptr_is_collectible(obj));
            EXPECT_TRUE(obj->is_non_moving());
        }
        EXPECT_NE(SlabAllocator::from_object(first),
                  SlabAllocator::from_object(second));
        EXPECT_FALSE(text->is_non_moving());
        EXPECT_FALSE(large->is_non_moving());
        EXPECT_EQ(vm.global_builtins_module().extract(),
                  second->defining_module.extract());
        EXPECT_STREQ(L"stable", text->data);
        EXPECT_EQ(42, large->bytes[DefaultSlabSize - 1]);
        EXPECT_EQ(1u, shape->transition_count());
    }

    TEST(ThreadState, StableAllocationStartsOldAndNonMoving)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        CodeObject *code = test::make_stable_test_code(*thread).extract();
        EXPECT_FALSE(code->is_forwarded());
        EXPECT_TRUE(code->is_non_moving());
        constexpr auto expected = CLOVERVM_ENABLE_GENERATIONAL_GC
                                      ? HeapGenerationState::OldRemembered
                                      : HeapGenerationState::Old;
        EXPECT_EQ(expected, code->generation_state());
    }

    TEST(ThreadState, ReplacingPropertyAndArraySlotsStoresNewValue)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        auto name = context.vm().get_or_create_interned_string_value(L"attr");
        auto *cls = thread->make_internal_raw<ClassObject>(
            thread, name, 0, context.vm().list_class(), NativeLayoutId::List);
        auto *list = thread->make_internal_raw<List>(cls);
        auto *property = thread->make_object_raw<String>(L"property");
        auto *element = thread->make_object_raw<String>(L"element");
        auto *replacement = thread->make_object_raw<String>(L"replacement");
        Value value = Value::from_oop(replacement);
        ASSERT_TRUE(list->set_own_property(context.thread(), name,
                                           Value::from_oop(property))
                        .value());
        auto location = list->get_shape()->resolve_present_property(name);
        list->append(thread, Value::from_oop(element));

        list->write_storage_location(thread, location, value);
        list->set_item_unchecked(thread, 0, value);
        EXPECT_EQ(value, list->read_storage_location(location));
        EXPECT_EQ(value, list->item_unchecked(0));
    }

    TEST(ThreadState, ExactContainerShapesAreCachedForBootstrapAndNewThreads)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        StackRoot<TValue<List>> list(thread, thread->make_object_value<List>());
        StackRoot<TValue<Tuple>> tuple(thread,
                                       thread->make_object_value<Tuple>(0));
        EXPECT_EQ(list.extract()->get_shape(), thread->get_exact_list_shape());
        EXPECT_EQ(tuple.extract()->get_shape(),
                  thread->get_exact_tuple_shape());
        ThreadState *child = context.vm().make_new_thread();
        EXPECT_EQ(thread->get_exact_list_shape(),
                  child->get_exact_list_shape());
        EXPECT_EQ(thread->get_exact_tuple_shape(),
                  child->get_exact_tuple_shape());
        EXPECT_EQ(thread->get_exact_string_shape(),
                  child->get_exact_string_shape());
    }

    TEST(SafepointRequests, BarePollAndCollectionCoalesceUntilCleared)
    {
        SafepointRequests requests;
        EXPECT_FALSE(requests.pending());
        EXPECT_FALSE(
            requests.requested(SafepointAction::ExplicitFullCollection));

        requests.request_poll_for_testing();
        EXPECT_TRUE(requests.pending());
        EXPECT_FALSE(
            requests.requested(SafepointAction::ExplicitFullCollection));

        requests.request(SafepointAction::ExplicitFullCollection);
        requests.request(SafepointAction::ExplicitFullCollection);
        requests.request_poll_for_testing();
        EXPECT_TRUE(requests.pending());
        EXPECT_TRUE(
            requests.requested(SafepointAction::ExplicitFullCollection));

        requests.clear();
        EXPECT_FALSE(requests.pending());
        EXPECT_FALSE(
            requests.requested(SafepointAction::ExplicitFullCollection));
    }

    TEST(SafepointRequests, InspectAfterRequestersHaveJoined)
    {
        SafepointRequests requests;
        std::thread poll([&] { requests.request_poll_for_testing(); });
        std::thread collect(
            [&] { requests.request(SafepointAction::ExplicitFullCollection); });
        poll.join();
        collect.join();

        EXPECT_TRUE(requests.pending());
        EXPECT_TRUE(
            requests.requested(SafepointAction::ExplicitFullCollection));
        requests.clear();
        requests.request_poll_for_testing();
        EXPECT_TRUE(requests.pending());
        EXPECT_FALSE(
            requests.requested(SafepointAction::ExplicitFullCollection));
    }

    TEST(ThreadState, SafepointRequestReadsVmFlag)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        // Bootstrap allocations may already have requested collection. This
        // test checks forwarding of an explicitly controlled VM flag.
        context.vm().clear_safepoint_request();
        EXPECT_FALSE(thread->safepoint_requested());

        context.vm().safepoint_requests().request_poll_for_testing();
        EXPECT_TRUE(thread->safepoint_requested());

        context.vm().clear_safepoint_request();
        EXPECT_FALSE(thread->safepoint_requested());

        auto &requests = context.vm().safepoint_requests();
        requests.request(SafepointAction::ExplicitFullCollection);
        EXPECT_TRUE(thread->safepoint_requested());
        context.vm().clear_safepoint_request();
        EXPECT_FALSE(
            requests.requested(SafepointAction::ExplicitFullCollection));
    }

    static CodeObject *make_return_42_test_code(test::VmTestContext &context)
    {
        ThreadState::ActivationScope activation_scope(context.thread());
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"<return-42>");
        CodeObjectBuilder builder(
            &context.vm(), nullptr,
            TValue<ModuleObject>::from_oop(context.make_test_module_object(
                name, context.vm().global_builtins_module().raw_value())),
            nullptr, name);
        builder.emit_lda_smi(0, 42).value();
        builder.emit_return(0).value();
        return builder.finalize().value();
    }

    TEST(ThreadState, SamplesAllocationAndSurvivalAcrossCommittedPolls)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        auto *thread = context.thread();
        ThreadState::ActivationScope active(thread);
        vm.set_allocation_budget_for_testing(0);
        // Reuse the same rooted function so the poll itself allocates nothing.
        StackRoot<TValue<Function>> function(
            thread,
            thread->make_object_value<Function>(
                TValue<CodeObject>::from_oop(make_return_42_test_code(context)),
                Optional<TValue<String>>::none()));
        auto poll = [&] {
            return thread->call_clovervm_function(function.value());
        };
        const auto &stats = vm.collection_statistics();
        vm.request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::from_smi(42), poll());
        // Let the first call unwind before establishing steady occupancy.
        vm.request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::from_smi(42), poll());
        ASSERT_TRUE(stats.latest);
        auto initial = stats.total.count;
        auto stable = stats.latest->stable_bytes_after;

        vm.safepoint_requests().request_poll_for_testing();
        ASSERT_EQ(Value::from_smi(42), poll());
        EXPECT_EQ(initial, stats.total.count);

        constexpr size_t stride = std::bit_ceil(sizeof(HandleChunk));
        auto *other = vm.make_new_thread();
        StackHeapRoot<HandleChunk> live(
            thread, other->make_internal_raw<HandleChunk>());
        auto *hole = other->make_internal_raw<HandleChunk>();
        auto *departing = vm.make_new_thread();
        StackHeapRoot<Float> survivor(thread,
                                      departing->make_object_raw<Float>(1.5));
        StackHeapRoot<Float> alias(thread, survivor.get());
        auto extent = departing->young_heap_for_testing().bytes_used();
        ASSERT_GT(extent, 0u);
        (void)departing->make_object_raw<Float>(2.5);
        vm.pop_thread_for_testing();

        vm.request_collection(CollectionKind::Minor);
        vm.request_collection(CollectionKind::Full);
        ASSERT_EQ(Value::from_smi(42), poll());
        EXPECT_EQ(initial + 1, stats.total.count);
        auto full = *stats.latest;
        EXPECT_EQ(CollectionKind::Full, full.kind);
        EXPECT_EQ(2 * extent, full.young_allocated_bytes);
        EXPECT_EQ(extent, full.promoted_bytes);
        EXPECT_EQ(alias.get(), survivor.get());
        EXPECT_EQ(full.old_bytes_after, full.old_copied_bytes + extent);
        EXPECT_EQ(2 * stride, full.stable_allocated_bytes);
        EXPECT_EQ(stable + stride, full.stable_bytes_after);

        EXPECT_EQ(hole, other->make_internal_raw<HandleChunk>());
        StackHeapRoot<Float> child(thread, thread->make_object_raw<Float>(3.5));
        vm.request_collection(CollectionKind::Minor);
        ASSERT_EQ(Value::from_smi(42), poll());
        auto next = *stats.latest;
        EXPECT_EQ(stride, next.stable_allocated_bytes);
        EXPECT_EQ(extent, next.young_allocated_bytes);
        EXPECT_EQ(extent, next.promoted_bytes);
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        EXPECT_EQ(CollectionKind::Minor, next.kind);
        EXPECT_EQ(0u, next.old_copied_bytes);
        EXPECT_EQ(full.old_bytes_after + extent, next.old_bytes_after);
        EXPECT_EQ(stable + 2 * stride, next.stable_bytes_after);
#else
        EXPECT_EQ(CollectionKind::Full, next.kind);
        EXPECT_EQ(stable + stride, next.stable_bytes_after);
#endif

        for(auto kind: {CollectionKind::Minor, CollectionKind::Full})
        {
            vm.request_collection(kind);
            ASSERT_EQ(Value::from_smi(42), poll());
            EXPECT_EQ(0u, stats.latest->young_allocated_bytes);
            EXPECT_EQ(0u, stats.latest->stable_allocated_bytes);
            EXPECT_EQ(0u, stats.latest->promoted_bytes);
        }
        EXPECT_EQ(initial + 4, stats.total.count);
        EXPECT_EQ(next.old_bytes_after, stats.latest->old_copied_bytes);
        EXPECT_EQ(stable + stride, stats.latest->stable_bytes_after);
    }

    TEST(ThreadState, LoopSafepointServicesPressureBeforeReturn)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        unsigned polls = 0;
        vm.set_allocation_budget_for_testing(DefaultSlabSize);
        vm.set_safepoint_callback_for_testing(
            [](void *opaque, ThreadState *, Value accumulator, Value *fp,
               CodeObject *code, uint32_t offset,
               const PublishedFrameState &frame) {
                if(Bytecode(code->code[offset]) != Bytecode::LoopJumpIfTrue)
                    return;
                EXPECT_EQ(fp, frame.frame_pointer);
                EXPECT_EQ(code->interpreted_pc_for_offset(offset),
                          frame.resume_pc);
                EXPECT_EQ(accumulator, frame.accumulator_or_not_present);
                ++*static_cast<unsigned *>(opaque);
            },
            &polls);
        EXPECT_EQ(Value::from_smi(42), context.run_file(LR"(
def run():
    anchor = [42]
    alias = anchor
    n = 8000.0
    while n:
        n = n - 1.0
    assert anchor is alias
    return anchor[0]
run()
)"));
        vm.set_safepoint_callback_for_testing(nullptr, nullptr);
        EXPECT_GT(polls, 0u);
    }

    TEST(ThreadState, CallSafepointPublishesCommittedCalleeFrame)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        CodeObject *code = make_return_42_test_code(context);
        StackRoot<TValue<Function>> function(
            thread, thread->make_object_value<Function>(
                        TValue<CodeObject>::from_oop(code),
                        Optional<TValue<String>>::none()));
        TargetSafepointRecorder recorder;
        recorder.expected_function = &function;
        begin_recording_target_safepoints(context, &recorder, code);

        Value result = thread->call_clovervm_function(function.value());

        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(bytecode_length(Bytecode::Enter), recorder.pc_offset);
        EXPECT_NE(thread->clover_frame_sentinel(),
                  recorder.record.frame_pointer);
    }

    TEST(ThreadState, ReturnSafepointPublishesAccumulatorInCallerFrame)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        CodeObject *code = make_return_42_test_code(context);
        CodeObject *adapter =
            context.vm().clover_function_entry_adapter(thread, 0).value();
        TargetSafepointRecorder recorder;
        begin_recording_target_safepoints(context, &recorder, adapter);

        Value result = thread->run_clovervm_code_object(code);

        EXPECT_EQ(Value::from_smi(42), result);
        EXPECT_EQ(11u, recorder.pc_offset);
        EXPECT_NE(thread->clover_frame_sentinel(),
                  recorder.record.frame_pointer);
        EXPECT_EQ(Value::from_smi(42),
                  recorder.record.accumulator_or_not_present);
    }

    TEST(ThreadState, HashValueReturnsCanonicalSmiHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);

        Expected<TValue<SMI>> result = thread->hash_value(Value::from_smi(-1));

        ASSERT_FALSE(result.has_exception());
        EXPECT_EQ(TValue<SMI>::from_smi(-2), result.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, HashValueCallsDunderHashAndCanonicalizesResult)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        context.vm().set_fire_every_safepoint_for_testing(true);
        Value pair_value = context.run_file(L"class C:\n"
                                            L"    def __hash__(self):\n"
                                            L"        return 10 ** 100\n"
                                            L"obj = C()\n"
                                            L"(obj, hash(obj))\n");
        ASSERT_FALSE(pair_value.is_exception_marker());
        ASSERT_TRUE(has_native_layout<Tuple>(pair_value));
        Tuple *pair = pair_value.get_ptr<Tuple>();
        Value expected = pair->item_unchecked(1);
        ASSERT_TRUE(expected.is_smi());

        Expected<TValue<SMI>> result =
            thread->hash_value(pair->item_unchecked(0));

        ASSERT_FALSE(result.has_exception());
        EXPECT_EQ(expected, result.value().raw_value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, HashValuePropagatesHashErrors)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __hash__(self):\n"
                                        L"        return 'not an int'\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, HashValuePropagatesHashExceptions)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __hash__(self):\n"
                                        L"        raise ValueError\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"ValueError");
    }

    TEST(ThreadState, HashValuePropagatesMissingHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value list = context.run_file(L"[]\n");
        ASSERT_FALSE(list.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(list);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, HashValuePropagatesDisabledHash)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    __hash__ = None\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<TValue<SMI>> result = thread->hash_value(object);

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"TypeError");
    }

    TEST(ThreadState, TestEqualUsesPythonEqualityAndTruthiness)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        context.vm().set_fire_every_safepoint_for_testing(true);
        Value pair_value = context.run_file(L"class Truthy:\n"
                                            L"    def __eq__(self, other):\n"
                                            L"        return 1\n"
                                            L"class Falsey:\n"
                                            L"    def __eq__(self, other):\n"
                                            L"        return 0\n"
                                            L"(Truthy(), Falsey())\n");
        ASSERT_FALSE(pair_value.is_exception_marker());
        ASSERT_TRUE(has_native_layout<Tuple>(pair_value));
        StackRoot<TValue<Tuple>> pair_owner(
            thread, TValue<Tuple>::from_value_unchecked(pair_value));

        Expected<bool> truthy = thread->test_equal(
            pair_owner.extract()->item_unchecked(0), Value::None());
        ASSERT_FALSE(truthy.has_exception());
        EXPECT_TRUE(truthy.value());

        Expected<bool> falsey = thread->test_equal(
            pair_owner.extract()->item_unchecked(1), Value::None());
        ASSERT_FALSE(falsey.has_exception());
        EXPECT_FALSE(falsey.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, TestEqualPropagatesEqualityErrors)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class C:\n"
                                        L"    def __eq__(self, other):\n"
                                        L"        raise ValueError\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<bool> result = thread->test_equal(object, Value::None());

        EXPECT_TRUE(result.has_exception());
        expect_pending_exception(thread, L"ValueError");
    }

    TEST(ThreadState, TestEqualAcceptsDefaultObjectTruthiness)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope active_thread(thread);
        Value object = context.run_file(L"class Result:\n"
                                        L"    pass\n"
                                        L"class C:\n"
                                        L"    def __eq__(self, other):\n"
                                        L"        return Result()\n"
                                        L"C()\n");
        ASSERT_FALSE(object.is_exception_marker());

        Expected<bool> result = thread->test_equal(object, Value::None());

        ASSERT_FALSE(result.has_exception());
        EXPECT_TRUE(result.value());
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, ExceptionFactoriesDistinguishNoArgsFromEmptyString)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_builtin_name(L"ValueError"));
        StackRoot<TValue<Exception>> empty(
            thread, make_exception_object_no_args(thread, cls));
        StackRoot<TValue<Exception>> explicit_empty(
            thread, make_exception_object_with_string(thread, cls, L""));
        EXPECT_TRUE(empty.extract()->args.extract()->empty());
        ASSERT_EQ(1u, explicit_empty.extract()->args.extract()->size());
        EXPECT_STREQ(L"", explicit_empty.extract()
                              ->args.extract()
                              ->item_unchecked(0)
                              .get_ptr<String>()
                              ->data);
        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(cls.extract(), empty.extract()->get_shape()->get_class());
    }

    TEST(ThreadState, ExceptionFactoryKeepsArgumentsWithoutConvertingThem)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_builtin_name(L"ValueError"));
        StackRoot<TValue<Tuple>> args(thread,
                                      thread->make_object_value<Tuple>(2));
        args.extract()->initialize_item_unchecked(
            thread, 0, interned_string(thread, L"bad").raw_value());
        args.extract()->initialize_item_unchecked(thread, 1,
                                                  Value::from_smi(42));
        StackRoot<TValue<Exception>> exception(
            thread, make_exception_object(thread, cls, args.value()));
        EXPECT_EQ(args.value(), exception.extract()->args.value());
        Value text = exception_args_to_string(thread, exception.value());
        ASSERT_FALSE(text.is_exception_marker());
        EXPECT_STREQ(L"('bad', 42)", text.get_ptr<String>()->data);
        Value representation =
            value_to_repr_string(thread, exception.raw_value());
        ASSERT_FALSE(representation.is_exception_marker());
        EXPECT_STREQ(L"ValueError('bad', 42)",
                     representation.get_ptr<String>()->data);
        StackRoot<TValue<Exception>> single(
            thread,
            make_exception_object_with_arg(thread, cls, Value::from_smi(7)));
        ASSERT_EQ(1u, single.extract()->args.extract()->size());
        EXPECT_EQ(Value::from_smi(7),
                  single.extract()->args.extract()->item_unchecked(0));
        text = exception_args_to_string(thread, single.value());
        ASSERT_FALSE(text.is_exception_marker());
        EXPECT_STREQ(L"7", text.get_ptr<String>()->data);
        EXPECT_FALSE(thread->has_pending_exception());
    }

    TEST(ThreadState, GenericExceptionFactorySelectsStopIterationLayout)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<ClassObject> cls = TValue<ClassObject>::from_oop(
            thread->class_for_native_layout(NativeLayoutId::StopIteration));
        StackRoot<TValue<Exception>> empty(
            thread, make_exception_object_no_args(thread, cls));
        StackRoot<TValue<Exception>> none(
            thread, make_exception_object_with_arg(thread, cls, Value::None()));
        StackRoot<TValue<Exception>> number(
            thread,
            make_exception_object_with_arg(thread, cls, Value::from_smi(42)));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(empty.raw_value()));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(none.raw_value()));
        ASSERT_TRUE(has_native_layout<StopIterationObject>(number.raw_value()));
        EXPECT_TRUE(empty.extract()->args.extract()->empty());
        EXPECT_EQ(1u, none.extract()->args.extract()->size());
        EXPECT_EQ(Value::None(),
                  empty.raw_value().get_ptr<StopIterationObject>()->value);
        EXPECT_EQ(Value::None(),
                  none.raw_value().get_ptr<StopIterationObject>()->value);
        EXPECT_EQ(Value::from_smi(42),
                  number.raw_value().get_ptr<StopIterationObject>()->value);
    }

    TEST(ThreadState, ExceptionFormattingRestoresCompactPendingState)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        (void)thread->set_pending_stop_iteration_no_value();
        EXPECT_EQ(L"StopIteration", format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_TRUE(thread->pending_stop_iteration_value().is_not_present());
        (void)thread->set_pending_stop_iteration_value(Value::None());
        EXPECT_EQ(L"StopIteration: None",
                  format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::None(), thread->pending_stop_iteration_value());
        (void)thread->set_pending_stop_iteration_value(Value::from_smi(42));
        EXPECT_EQ(L"StopIteration: 42",
                  format_pending_python_exception(thread));
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::from_smi(42), thread->pending_stop_iteration_value());
    }

    TEST(ThreadState, PendingExceptionObjectStoresTypedObject)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *base_exception =
            context.vm().class_for_native_layout(NativeLayoutId::Exception);
        ThreadState::ActivationScope active_thread(thread);
        TValue<Exception> exception = make_exception_object_with_string(
            thread, TValue<ClassObject>::from_oop(base_exception), L"boom");

        EXPECT_TRUE(thread->set_pending_exception_object(exception)
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        EXPECT_EQ(exception, thread->pending_exception_object());
    }

    TEST(ThreadState, PendingStopIterationNoValueUsesNotPresent)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(thread->set_pending_stop_iteration_no_value()
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_TRUE(thread->pending_stop_iteration_value().is_not_present());
    }

    TEST(ThreadState, PendingStopIterationValueDistinguishesNone)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(thread->set_pending_stop_iteration_value(Value::None())
                        .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::StopIteration,
                  thread->pending_exception_kind());
        EXPECT_EQ(Value::None(), thread->pending_stop_iteration_value());
        EXPECT_FALSE(thread->pending_stop_iteration_value().is_not_present());
    }

    TEST(ThreadState, ClearPendingExceptionResetsState)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();

        EXPECT_TRUE(
            thread->set_pending_stop_iteration_value(Value::from_smi(42))
                .is_exception_marker());
        thread->clear_pending_exception();

        EXPECT_FALSE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::None, thread->pending_exception_kind());
    }

    TEST(ThreadState, PendingExceptionStringCreatesExceptionObject)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *base_exception =
            context.vm().class_for_native_layout(NativeLayoutId::Exception);
        ThreadState::ActivationScope active_thread(thread);

        EXPECT_TRUE(
            thread
                ->set_pending_exception_string(
                    TValue<ClassObject>::from_oop(base_exception), L"boom")
                .is_exception_marker());

        EXPECT_TRUE(thread->has_pending_exception());
        EXPECT_EQ(PendingExceptionKind::Object,
                  thread->pending_exception_kind());
        TValue<Exception> exception = thread->pending_exception_object();
        EXPECT_EQ(base_exception,
                  exception.extract()->get_shape()->get_class());
        EXPECT_STREQ(
            L"boom",
            cl::test::native_exception_message(exception).extract()->data);
    }

    TEST(ThreadState, StopIterationObjectStoresValueSlot)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *stop_iteration =
            context.vm().class_for_native_layout(NativeLayoutId::StopIteration);
        ThreadState::ActivationScope active_thread(thread);

        TValue<StopIterationObject> exception =
            make_stop_iteration_object_with_value(
                thread, TValue<ClassObject>::from_oop(stop_iteration),
                Value::from_smi(42));

        EXPECT_EQ(Value::from_smi(42), exception.extract()->value);
        ASSERT_EQ(1u, exception.extract()->args.extract()->size());
        EXPECT_EQ(Value::from_smi(42),
                  exception.extract()->args.extract()->item_unchecked(0));
        TValue<Exception> base_exception =
            TValue<Exception>::from_value_assumed(exception.raw_value());
        EXPECT_EQ(exception.raw_value(), base_exception.raw_value());
    }

    TEST(ThreadState, StopIterationObjectDefaultsValueToNone)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ClassObject *stop_iteration =
            context.vm().class_for_native_layout(NativeLayoutId::StopIteration);
        ThreadState::ActivationScope active_thread(thread);

        TValue<StopIterationObject> exception =
            make_stop_iteration_object_no_value(
                thread, TValue<ClassObject>::from_oop(stop_iteration));

        EXPECT_TRUE(exception.extract()->value.value().is_none());
        EXPECT_TRUE(exception.extract()->args.extract()->empty());
    }

    TEST(ThreadState, StopIterationObjectPreservesExplicitNoneArgument)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        TValue<StopIterationObject> exception =
            make_stop_iteration_object_with_value(
                thread,
                TValue<ClassObject>::from_oop(thread->class_for_native_layout(
                    NativeLayoutId::StopIteration)),
                Value::None());
        EXPECT_TRUE(exception.extract()->value.value().is_none());
        ASSERT_EQ(1u, exception.extract()->args.extract()->size());
        EXPECT_EQ(Value::None(),
                  exception.extract()->args.extract()->item_unchecked(0));
    }

    TEST(ThreadState, ShapeKeyMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(string.extract()->get_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(string.raw_value())));
        EXPECT_EQ(context.vm().smi_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::from_smi(42))));
        EXPECT_EQ(
            context.vm().bool_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::True())));
        EXPECT_EQ(
            context.vm().bool_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::False())));
        EXPECT_EQ(
            context.vm().none_shape(),
            context.vm().shape_for_key(ShapeKey::from_value(Value::None())));
        EXPECT_EQ(context.vm().not_implemented_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::NotImplemented())));
        EXPECT_EQ(context.vm().ellipsis_shape(),
                  context.vm().shape_for_key(
                      ShapeKey::from_value(Value::Ellipsis())));

        EXPECT_EQ(ShapeKey::from_value(Value::True()),
                  ShapeKey::from_value(Value::False()));
        EXPECT_NE(ShapeKey::from_value(Value::None()),
                  ShapeKey::from_value(Value::NotImplemented()));
        EXPECT_NE(ShapeKey::from_value(Value::NotImplemented()),
                  ShapeKey::from_value(Value::Ellipsis()));
    }

    TEST(ThreadState, ClassOfValueMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(context.vm().str_class(),
                  thread->class_of_value(string.raw_value()));
        EXPECT_EQ(context.vm().int_class(),
                  thread->class_of_value(Value::from_smi(42)));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->class_of_value(Value::True()));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->class_of_value(Value::False()));
        EXPECT_EQ(context.vm().none_type_class(),
                  thread->class_of_value(Value::None()));
        EXPECT_EQ(context.vm().not_implemented_type_class(),
                  thread->class_of_value(Value::NotImplemented()));
        EXPECT_EQ(context.vm().ellipsis_type_class(),
                  thread->class_of_value(Value::Ellipsis()));
    }

    TEST(ThreadState, ShapeOfValueMapsPointerAndInlineValues)
    {
        test::VmTestContext context;
        ThreadState *thread = context.thread();
        TValue<String> string =
            context.vm().get_or_create_interned_string_value(L"value");

        EXPECT_EQ(string.extract()->get_shape(),
                  thread->shape_of_value(string.raw_value()));
        EXPECT_EQ(context.vm().smi_shape(),
                  thread->shape_of_value(Value::from_smi(42)));
        EXPECT_EQ(context.vm().int_class(),
                  thread->shape_of_value(Value::from_smi(42))->get_class());
        EXPECT_EQ(context.vm().bool_shape(),
                  thread->shape_of_value(Value::True()));
        EXPECT_EQ(context.vm().bool_shape(),
                  thread->shape_of_value(Value::False()));
        EXPECT_EQ(context.vm().bool_class(),
                  thread->shape_of_value(Value::True())->get_class());
        EXPECT_EQ(context.vm().none_shape(),
                  thread->shape_of_value(Value::None()));
        EXPECT_EQ(context.vm().none_type_class(),
                  thread->shape_of_value(Value::None())->get_class());
        EXPECT_EQ(context.vm().not_implemented_shape(),
                  thread->shape_of_value(Value::NotImplemented()));
        EXPECT_EQ(context.vm().not_implemented_type_class(),
                  thread->shape_of_value(Value::NotImplemented())->get_class());
        EXPECT_EQ(context.vm().ellipsis_shape(),
                  thread->shape_of_value(Value::Ellipsis()));
        EXPECT_EQ(context.vm().ellipsis_type_class(),
                  thread->shape_of_value(Value::Ellipsis())->get_class());

        TValue<String> dunder_class_name = context.vm().dunder_class_name();
        Shape *inline_shapes[] = {
            context.vm().smi_shape(), context.vm().bool_shape(),
            context.vm().none_shape(), context.vm().not_implemented_shape(),
            context.vm().ellipsis_shape()};
        for(Shape *shape: inline_shapes)
        {
            ASSERT_EQ(1u, shape->property_count());
            EXPECT_EQ(1u, shape->present_count());
            EXPECT_EQ(0, shape->get_next_slot_index());
            DescriptorLookup lookup =
                shape->lookup_descriptor_including_latent(dunder_class_name);
            ASSERT_TRUE(lookup.is_present());
            EXPECT_FALSE(lookup.storage_location().is_found());
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::ReadOnly));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::StableSlot));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::SpecialRead));
            EXPECT_TRUE(lookup.info.has_flag(DescriptorFlag::SpecialMutate));
            EXPECT_EQ(DescriptorSpecialKind::ShapeClass,
                      lookup.info.special_kind());
        }
    }

    TEST(ThreadState, CanonicalBuiltinRegistryIncludesPublicAndInternalClasses)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        ModuleObject *builtins =
            context.vm().global_builtins_module().extract();
        Shape *shape = builtins->get_shape();
        size_t class_count = 0;
        for(uint32_t idx = 0; idx < shape->property_count(); ++idx)
        {
            TValue<String> name = shape->get_property_name(idx);
            Value value = builtins->get_own_property(name);
            if(has_native_layout<ClassObject>(value))
            {
                ++class_count;
                name = value.get_ptr<ClassObject>()->get_name();
                EXPECT_EQ(value.get_ptr<ClassObject>(),
                          context.vm().builtin_class_by_name(name));
                EXPECT_EQ(value.get_ptr<ClassObject>(),
                          context.thread()->class_for_builtin_name(
                              name.extract()->data));
            }
        }
        EXPECT_GT(class_count, 20u);
        for(ClassObject *cls:
            {context.vm().none_type_class(),
             context.vm().not_implemented_type_class(),
             context.vm().ellipsis_type_class(), context.vm().slotdict_class()})
        {
            EXPECT_TRUE(
                builtins->get_own_property(cls->get_name()).is_not_present());
            EXPECT_EQ(cls, context.vm().builtin_class_by_name(cls->get_name()));
            EXPECT_EQ(cls, context.thread()->class_for_builtin_name(
                               cls->get_name().extract()->data));
        }
        for(size_t idx = 1; idx < static_cast<size_t>(NativeLayoutId::Count);
            ++idx)
        {
            ClassObject *cls = context.vm().class_for_native_layout(
                static_cast<NativeLayoutId>(idx));
            if(cls != nullptr)
            {
                EXPECT_EQ(cls,
                          context.vm().builtin_class_by_name(cls->get_name()));
            }
        }
    }

    TEST(ThreadState, CanonicalExceptionLookupIgnoresRebindingAndDeletion)
    {
        test::VmTestContext context;
        ThreadState::ActivationScope activation(context.thread());
        ModuleObject *builtins =
            context.vm().global_builtins_module().extract();
        TValue<String> name =
            context.vm().get_or_create_interned_string_value(L"TypeError");
        ClassObject *canonical =
            context.thread()->class_for_builtin_name(L"TypeError");
        for(Value replacement: {Value::None(), Value::from_smi(7),
                                Value::from_oop(context.vm().int_class())})
        {
            ASSERT_TRUE(
                builtins->set_own_property(context.thread(), name, replacement)
                    .value());
            EXPECT_EQ(canonical,
                      context.thread()->class_for_builtin_name(L"TypeError"));
            EXPECT_TRUE(context.thread()
                            ->set_pending_builtin_exception_string(
                                L"TypeError", L"native failure")
                            .is_exception_marker());
            EXPECT_EQ(canonical, context.thread()
                                     ->pending_exception_object()
                                     .extract()
                                     ->get_shape()
                                     ->get_class());
            context.thread()->clear_pending_exception();
        }
        ASSERT_TRUE(delete_module_global(context.thread(), builtins, name));
        EXPECT_EQ(canonical,
                  context.thread()->class_for_builtin_name(L"TypeError"));
        EXPECT_TRUE(context.thread()
                        ->set_pending_builtin_exception_none(L"TypeError")
                        .is_exception_marker());
        EXPECT_EQ(canonical, context.thread()
                                 ->pending_exception_object()
                                 .extract()
                                 ->get_shape()
                                 ->get_class());
        context.thread()->clear_pending_exception();
    }
}  // namespace cl
