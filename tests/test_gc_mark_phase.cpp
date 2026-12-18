#include "gc/strong_marker.h"
#include "gc_test_heap.h"

#include "builtin_types/float.h"
#include "builtin_types/list.h"
#include "builtin_types/str.h"
#include "gc/clover_heap_adapter.h"
#include "gc/evacuation_sources.h"
#include "gc_test_helpers.h"
#include "memory/heap_constants.h"
#include "memory/heap_construction.h"
#include "memory/native_layout_descriptor.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/instance.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "object_model/validity_cell.h"
#include "object_model/vm_array_backing.h"
#include "runtime/expanded_call.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <unordered_set>
#include <variant>
#include <vector>

namespace
{
    namespace fixture = cl::gc::test;
    using fixture::TestCell;
    using fixture::TestCollectionKind;
    using fixture::TestHeap;
    using fixture::TestHeapAdapter;
    using fixture::TestObject;
    using fixture::TestSlot;

    // Independent fixed-point oracle over the fixture's declared graph. It
    // neither calls adapter/slot methods nor reads the collector's mark state.
    std::unordered_set<TestObject *>
    expected_reachable(const TestHeap &heap, std::span<const TestCell> roots)
    {
        std::unordered_set<TestObject *> reachable;
        auto include = [&](const TestCell &cell) {
            auto pointer = std::get_if<TestObject *>(&cell.contents);
            return pointer != nullptr && *pointer != nullptr &&
                   reachable.insert(*pointer).second;
        };
        for(const TestCell &root: roots)
        {
            include(root);
        }
        bool changed;
        do
        {
            changed = false;
            for(const auto &object: heap.objects())
            {
                if(!reachable.contains(object.get()))
                {
                    continue;
                }
                for(const TestCell &cell: object->strong_cells)
                {
                    changed = include(cell) || changed;
                }
            }
        }
        while(changed);
        return reachable;
    }

    void expect_closure(TestHeap &heap, std::span<TestCell> roots)
    {
        auto expected = expected_reachable(heap, roots);
        std::vector<TestCell> original_roots(roots.begin(), roots.end());
        std::vector<std::vector<TestCell>> original_cells;
        std::vector<std::vector<TestCell>> original_weak;
        for(const auto &object: heap.objects())
        {
            original_cells.push_back(object->strong_cells);
            original_weak.push_back(object->weak_cells);
        }

        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        fixture::ScanCounts scans;
        cl::gc::StrongMarker mark(adapter, fixture::ScanObserver{scans});
        for(TestCell &root: roots)
        {
            mark.add_root(TestSlot(root));
        }
        mark.drain();

        EXPECT_FALSE(adapter.is_marked(nullptr));
        EXPECT_EQ(original_roots,
                  std::vector<TestCell>(roots.begin(), roots.end()));
        size_t idx = 0;
        for(const auto &object: heap.objects())
        {
            SCOPED_TRACE(object->logical_identity);
            bool live = expected.contains(object.get());
            EXPECT_EQ(live, adapter.is_marked(object.get()));
            EXPECT_EQ(live ? 1u : 0u, scans[object.get()]);
            EXPECT_EQ(original_cells[idx], object->strong_cells);
            EXPECT_EQ(original_weak[idx], object->weak_cells);
            ++idx;
        }
    }
}  // namespace

TEST(GCMarkPhase, EmptyRootsAndNonReferenceCellsDoNotDiscoverObjects)
{
    TestHeap heap;
    expect_closure(heap, {});
    heap.make_object();
    expect_closure(heap, {});
    std::array roots = {TestCell::immediate(17), TestCell::reference(nullptr)};
    expect_closure(heap, roots);
}

TEST(GCMarkPhase, CyclesSharingDuplicateRootsAndWeakEdges)
{
    TestHeap heap;
    TestObject *a = heap.make_object();
    TestObject *b = heap.make_object();
    TestObject *c = heap.make_object();
    TestObject *shared = heap.make_object();
    TestObject *weak_only = heap.make_object();
    TestObject *garbage = heap.make_object();
    a->strong_cells = {TestCell::reference(a),  TestCell::reference(b),
                       TestCell::reference(b),  TestCell::reference(shared),
                       TestCell::immediate(-1), TestCell::reference(nullptr)};
    b->strong_cells = {TestCell::reference(c), TestCell::reference(shared)};
    c->strong_cells = {TestCell::reference(a)};
    a->weak_cells = {TestCell::reference(weak_only), TestCell::immediate(0),
                     TestCell::immediate(-7), TestCell::reference(nullptr)};
    // A disconnected object pointing into the live graph must not itself
    // become reachable. Nor may the weak-only object's strong children.
    garbage->strong_cells = {TestCell::reference(a)};
    weak_only->strong_cells = {TestCell::reference(garbage)};
    std::array roots = {TestCell::reference(a), TestCell::reference(a),
                        TestCell::reference(b)};
    expect_closure(heap, roots);
}

TEST(GCMarkPhase, LongChainDoesNotRequireRecursiveTraversal)
{
    TestHeap heap;
    constexpr size_t length = 50000;
    TestObject *head = heap.make_object();
    TestObject *last = head;
    for(size_t idx = 1; idx < length; ++idx)
    {
        TestObject *next = heap.make_object();
        last->strong_cells.push_back(TestCell::reference(next));
        last = next;
    }
    std::array roots = {TestCell::reference(head)};
    expect_closure(heap, roots);
}

TEST(GCMarkPhase, FreshContextsDoNotInheritMarks)
{
    TestHeap heap;
    TestObject *a = heap.make_object();
    TestObject *b = heap.make_object();
    TestObject *c = heap.make_object();
    a->strong_cells = {TestCell::reference(b)};
    std::array roots = {TestCell::reference(a)};
    expect_closure(heap, roots);
    expect_closure(heap, roots);
    roots[0] = TestCell::reference(c);
    expect_closure(heap, roots);
}

TEST(GCMarkPhase, GeneratedGraphsMatchIndependentOracle)
{
    std::mt19937 random(0x6c6f7665);
    for(size_t trial = 0; trial < 160; ++trial)
    {
        SCOPED_TRACE(trial);
        TestHeap heap;
        size_t count = random() % 33;
        for(size_t idx = 0; idx < count; ++idx)
        {
            heap.make_object();
        }
        auto random_cell = [&]() {
            size_t choice = random() % (count + 2);
            if(choice < count)
            {
                return TestCell::reference(heap.objects()[choice].get());
            }
            return choice == count ? TestCell::reference(nullptr)
                                   : TestCell::immediate(random());
        };
        for(const auto &object: heap.objects())
        {
            size_t cells = random() % 9;
            for(size_t idx = 0; idx < cells; ++idx)
            {
                object->strong_cells.push_back(random_cell());
            }
            object->weak_cells.push_back(random_cell());
        }
        std::vector<TestCell> roots;
        size_t root_count = random() % 9;
        for(size_t idx = 0; idx < root_count; ++idx)
        {
            roots.push_back(random_cell());
        }
        expect_closure(heap, roots);
    }
}

TEST(GCCloverHeapAdapter, OverflowSlotsRetainAliasesFromDepartedThread)
{
    cl::test::VmTestContext context;
    cl::ThreadState *thread = context.thread();
    cl::ThreadState::ActivationScope activation(thread);
    // The VM inventory must include heaps whose allocating thread has exited.
    cl::Float *child;
    {
        auto *other = context.vm().make_new_thread();
        cl::ThreadState::ActivationScope active_other(other);
        child = other->make_object_raw<cl::Float>(3.0);
    }
    context.vm().pop_thread_for_testing();
    cl::StackHeapRoot<cl::OverflowSlots> parent(
        thread, thread->make_internal_raw<cl::OverflowSlots>(3, 3));
    auto *disconnected = thread->make_internal_raw<cl::OverflowSlots>(0, 0);
    parent.get()->set(thread, 0, cl::Value::from_oop(child));
    parent.get()->set(thread, 1, cl::Value::from_oop(child));
    parent.get()->set(thread, 2, cl::Value::from_smi(42));

    cl::HeapObject *live_child = nullptr;
    ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
        EXPECT_EQ(nullptr, cl::test::trace_survivor(marks, disconnected));
        live_child = cl::test::trace_survivor(marks, child);
    }));

    ASSERT_NE(nullptr, live_child);
    ASSERT_EQ(live_child, parent.get()->get(0).as.ptr);
    EXPECT_EQ(parent.get()->get(0), parent.get()->get(1));
    EXPECT_EQ(3.0, parent.get()->get(0).get_ptr<cl::Float>()->value());
    EXPECT_EQ(cl::Value::from_smi(42), parent.get()->get(2));
}

TEST(GCCloverHeapAdapter, CacheTargetsAreStrongUntilCleared)
{
    cl::test::VmTestContext context;
    cl::ThreadState *thread = context.thread();
    cl::ThreadState::ActivationScope activation(thread);
    cl::CodeObject *code(context.compile_file(L"pass"));
    cl::TValue<cl::Float> constant(thread->make_object_value<cl::Float>(5.0));
    cl::TValue<cl::String> keyword(
        thread->make_object_value<cl::String>(L"gc-external-keyword"));
    cl::TValue<cl::Float> cache_only(thread->make_object_value<cl::Float>(9.0));
    code->constant_table.emplace_back(constant.raw_value());
    auto &caches = code->inline_caches;
    caches.function_call_caches.emplace_back();
    caches.function_call_caches.back().guard =
        cl::CallTargetGuard::exact(cache_only.extract());
    caches.expanded_call_caches.resize(1);
    auto &expanded = caches.expanded_call_caches.back();
    expanded.binding_plan = std::make_unique<cl::ExpandedCallCachedPlan>();
    expanded.binding_plan->keyword_names.emplace_back(keyword);
    cl::StackHeapRoot<cl::CodeObject> root(thread, code);
    cl::HeapObject *target = nullptr;
    cl::HeapObject *name = nullptr;
    cl::HeapObject *live_constant = nullptr;
    ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
        target = cl::test::trace_survivor(marks, cache_only.extract());
        name = cl::test::trace_survivor(marks, keyword.extract());
        live_constant = cl::test::trace_survivor(marks, constant.extract());
    }));

    ASSERT_NE(nullptr, target);
    ASSERT_NE(nullptr, name);
    ASSERT_NE(nullptr, live_constant);
    auto &live_caches = root.get()->inline_caches;
    auto &plan = live_caches.expanded_call_caches.back().binding_plan;
    EXPECT_EQ(target, live_caches.function_call_caches.back().guard.identity);
    EXPECT_EQ(name, plan->keyword_names[0].value().extract());
    ASSERT_EQ(live_constant, root.get()->constant_table.back().value().as.ptr);

    live_caches.clear();
    ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
        EXPECT_EQ(nullptr, cl::test::trace_survivor(marks, target));
        EXPECT_EQ(nullptr, cl::test::trace_survivor(marks, name));
        live_constant = cl::test::trace_survivor(marks, live_constant);
    }));
    ASSERT_NE(nullptr, live_constant);
    auto retained = root.get()->constant_table.back().value();
    ASSERT_EQ(live_constant, retained.as.ptr);
    EXPECT_EQ(5.0, retained.get_ptr<cl::Float>()->value());
}

TEST(GCCloverHeapAdapter, SafepointAfterLargeAllocation)
{
    cl::test::VmTestContext context;
    cl::VirtualMachine &vm = context.vm();
    if(vm.fire_every_safepoint_for_testing())
    {
        GTEST_SKIP() << "Requires allocation pressure to be the only safepoint "
                        "request";
    }
    cl::ThreadState &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);

    cl::CodeObject *program = context.compile_file(L"42\n");
    ASSERT_NE(nullptr, program);
    cl::TValue<cl::CodeObject> code(
        cl::TValue<cl::CodeObject>::from_oop(program));
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());
    cl::Value constant = cl::test::make_stable_test_code(thread).raw_value();
    program->constant_table.emplace_back(constant);

    // The cache is the only tracing edge to this target.
    cl::TValue<cl::Function> cache_target(
        thread.make_object_value<cl::Function>(
            code, cl::Optional<cl::TValue<cl::String>>::none()));
    auto &cache = program->inline_caches.function_call_caches.emplace_back();
    cache.guard = cl::CallTargetGuard::exact(cache_target.extract());

    ASSERT_FALSE(vm.fire_every_safepoint_for_testing());
    ASSERT_FALSE(thread.safepoint_requested());
    // The backing header pushes the extent beyond the pressure threshold.
    constexpr size_t bytes = cl::DefaultAllocationBudget;
    auto *pressure = thread.make_internal_raw<cl::RawArrayBacking>(bytes);
    ASSERT_NE(nullptr, pressure);
    ASSERT_TRUE(thread.safepoint_requested());
    ASSERT_TRUE(
        vm.safepoint_requests().requested(cl::SafepointAction::Collection));

    struct Observation
    {
        cl::CodeObject *program;
        cl::Value constant;
        cl::Function *cache_target;
        cl::RawArrayBacking *pressure;
        unsigned polls = 0;
    } observation{program, constant, cache_target.extract(), pressure};
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            ++state.polls;
            EXPECT_TRUE(marks.is_marked(state.program));
            EXPECT_TRUE(marks.is_marked(state.constant.as.ptr));
            cl::HeapObject *target =
                cl::test::trace_survivor(marks, state.cache_target);
            ASSERT_NE(nullptr, target);
            EXPECT_FALSE(marks.is_marked(state.pressure));
            EXPECT_EQ(state.constant,
                      state.program->constant_table.back().value());
            EXPECT_EQ(target,
                      state.program->inline_caches.function_call_caches.back()
                          .guard.identity);
        },
        &observation);
    cl::Value result = thread.run_clovervm_code_object(program);
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    EXPECT_EQ(1u, observation.polls);
    EXPECT_FALSE(
        vm.get_slab_pool().contains_active_address_for_testing(pressure));
    EXPECT_EQ(cl::Value::from_smi(42), result);
    EXPECT_FALSE(thread.safepoint_requested());
}

TEST(GCCloverHeapAdapter, ForcedCollectionSweepsAndRearmsEveryPoll)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);
    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    vm.set_allocation_budget_for_testing(0);
    vm.set_fire_every_safepoint_for_testing(true);
    for(int round = 0; round < 2; ++round)
    {
        ASSERT_TRUE(
            vm.safepoint_requests().requested(cl::SafepointAction::Collection));
        auto *dead =
            thread.make_internal_raw<cl::RawArrayBacking>(cl::DefaultSlabSize);
        ASSERT_TRUE(
            vm.get_slab_pool().contains_active_address_for_testing(dead));
        EXPECT_EQ(cl::Value::from_smi(42),
                  thread.run_clovervm_code_object(program.get()));
        EXPECT_FALSE(
            vm.get_slab_pool().contains_active_address_for_testing(dead));
    }
}

TEST(GCCloverHeapAdapter, AllocationPressureCollectsAtNextCommittedPoll)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);
    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    auto run = [&] {
        EXPECT_EQ(cl::Value::from_smi(42),
                  thread.run_clovervm_code_object(program.get()));
        EXPECT_FALSE(thread.safepoint_requested());
    };
    run();

    auto *other = vm.make_new_thread();
    cl::StackHeapRoot<cl::Float> survivor(
        other, other->make_object_raw<cl::Float>(17.25));
    auto allocate = [](cl::ThreadState &owner) {
        return owner.make_internal_raw<cl::RawArrayBacking>(
            cl::DefaultSlabSize);
    };
    auto active = [&](const void *address) {
        return vm.get_slab_pool().contains_active_address_for_testing(address);
    };

    // A dedicated backing costs slightly more than one slab in either heap.
    // Only the stable allocator rounds the extent to a lookup granule.
    vm.set_allocation_budget_for_testing(2 * cl::DefaultSlabSize);
    auto *first = allocate(thread);
    EXPECT_FALSE(thread.safepoint_requested());
    vm.safepoint_requests().request(cl::SafepointAction::Collection);
    run();
    EXPECT_FALSE(active(first));

    for(int round = 0; round < 2; ++round)
    {
        // Both explicit and pressure-triggered sweeps restore the budget.
        auto *a = allocate(thread);
        ASSERT_FALSE(thread.safepoint_requested());
        vm.safepoint_requests().request_poll_for_testing();
        run();
        EXPECT_TRUE(active(a));

        // A bare poll preserves the first charge across heaps. Exhausting
        // the budget schedules collection but leaves both mappings intact.
        auto *b = allocate(*other);
        EXPECT_TRUE(thread.safepoint_requested());
        EXPECT_TRUE(
            vm.safepoint_requests().requested(cl::SafepointAction::Collection));
        EXPECT_TRUE(active(a));
        EXPECT_TRUE(active(b));
        run();
        EXPECT_FALSE(active(a));
        EXPECT_FALSE(active(b));
        EXPECT_EQ(17.25, survivor->value());
    }
}

TEST(GCCloverHeapAdapter, FullCollectionPromotesAcrossThreadsAndMovesOldAgain)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);
    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    auto run = [&] {
        EXPECT_EQ(cl::Value::from_smi(42),
                  thread.run_clovervm_code_object(program.get()));
        EXPECT_FALSE(thread.safepoint_requested());
    };
    run();

    // Construct test sources directly while production layouts remain stable.
    auto make_young = [&](cl::BumpHeap &heap, double value) {
        auto *obj =
            cl::construct_object<cl::Float>(heap, vm.float_class(), value);
        obj->set_generation_state(cl::HeapGenerationState::Young);
        return obj;
    };
    auto &young = thread.young_heap_for_testing();
    auto *local = make_young(young, 1.25);
    cl::RegisteredBorrowedHeapRoot<cl::Float> local_root(&thread, &local);
    cl::BorrowedHeap<cl::Float> local_view(&local);
    cl::StackHeapRoot<cl::Float> local_copy(&thread, local);
    cl::Value alias = cl::Value::from_oop(local);
    cl::RegisteredBorrowedRoot<> alias_root(&thread, &alias);
    cl::Borrowed<> alias_view(&alias);
    cl::StackHeapRoot<cl::List> list(&thread,
                                     thread.make_object_raw<cl::List>());
    list->append(context.thread(), cl::Value::from_oop(local));
    auto &departed = vm.make_new_thread()->young_heap_for_testing();
    auto *other = make_young(departed, 2.5);
    cl::StackRoot<cl::TValue<cl::Float>> other_root(
        &thread, cl::TValue<cl::Float>::from_oop(other));
    cl::RegisteredRoot<> other_value(&thread, other_root.raw_value());
    cl::RegisteredHeapRoot<cl::Float> other_heap(&thread, other);
    auto *dedicated = departed.allocate(cl::DefaultSlabSize);
    vm.pop_thread_for_testing();

    for(int round = 0; round < 2; ++round)
    {
        auto *before = local;
        auto *other_before = other_root.extract();
        vm.safepoint_requests().request(cl::SafepointAction::Collection);
        run();

        std::array spaces{cl::gc::EvacuationSource{
            &vm.old_heap_for_testing(), cl::HeapGenerationState::Old}};
        cl::gc::EvacuationSources old(spaces);
        ASSERT_NE(before, local);
        ASSERT_NE(other_before, other_root.extract());
        ASSERT_TRUE(old.contains(local));
        ASSERT_TRUE(old.contains(other_root.extract()));
        EXPECT_EQ(local, local_root.get());
        EXPECT_EQ(local, local_view.get());
        EXPECT_EQ(local, local_copy.get());
        EXPECT_EQ(cl::Value::from_oop(local), alias_root.value());
        EXPECT_EQ(cl::Value::from_oop(local), alias_view.value());
        EXPECT_EQ(other_root.raw_value(), other_value.value());
        EXPECT_EQ(other_root.extract(), other_heap.get());
        EXPECT_EQ(1.25, local->value());
        EXPECT_EQ(2.5, other_root.extract()->value());
        EXPECT_EQ(cl::Value::from_oop(local), list->item_unchecked(0));
        EXPECT_EQ(&young, &thread.young_heap_for_testing());
        EXPECT_EQ(0u, young.bytes_reserved_for_testing());
        EXPECT_EQ(0u, departed.bytes_reserved_for_testing());
        EXPECT_FALSE(
            vm.get_slab_pool().contains_active_address_for_testing(dedicated));
        make_young(young, 3.75);
    }
}

TEST(GCCloverHeapAdapter, ExplicitCollectionReusesCycleSlotsAcrossHeaps)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);
    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    // Slot reuse is a stable-heap guarantee. Use constant tables for the
    // cycle and keep a neighbor live in each slab to prevent slab recycling.
    auto *left = vm.make_new_thread();
    auto *right = vm.make_new_thread();
    auto make_node = [](cl::ThreadState *owner) {
        return cl::test::make_stable_test_code(*owner).extract();
    };
    cl::CodeObject *a = make_node(left);
    cl::CodeObject *b = make_node(right);
    cl::StackHeapRoot<cl::CodeObject> left_neighbor(left, make_node(left));
    cl::StackHeapRoot<cl::CodeObject> right_neighbor(right, make_node(right));
    left_neighbor->constant_table.emplace_back(cl::Value::from_smi(17));
    right_neighbor->constant_table.emplace_back(cl::Value::from_smi(23));
    a->constant_table.emplace_back(cl::Value::from_oop(b));
    b->constant_table.emplace_back(cl::Value::from_oop(a));
    cl::StackHeapRoot<cl::CodeObject> rooted(&thread, a);

    auto collect = [&] {
        vm.safepoint_requests().request(cl::SafepointAction::Collection);
        EXPECT_EQ(cl::Value::from_smi(42),
                  thread.run_clovervm_code_object(program.get()));
        EXPECT_FALSE(thread.safepoint_requested());
        EXPECT_FALSE(
            vm.safepoint_requests().requested(cl::SafepointAction::Collection));
    };
    collect();
    ASSERT_EQ(a, rooted.get());
    EXPECT_EQ(cl::Value::from_oop(b), rooted->constant_table[0].value());
    EXPECT_EQ(cl::Value::from_oop(a), b->constant_table[0].value());

    rooted = nullptr;
    vm.safepoint_requests().request_poll_for_testing();
    ASSERT_EQ(cl::Value::from_smi(42),
              thread.run_clovervm_code_object(program.get()));
    EXPECT_NE(a, make_node(left));
    EXPECT_NE(b, make_node(right));

    for(int round = 0; round < 2; ++round)
    {
        collect();
        EXPECT_EQ(a, make_node(left));
        EXPECT_EQ(b, make_node(right));
        EXPECT_EQ(cl::Value::from_smi(17),
                  left_neighbor->constant_table[0].value());
        EXPECT_EQ(cl::Value::from_smi(23),
                  right_neighbor->constant_table[0].value());
    }
}

TEST(GCCloverHeapAdapter, CollectionCompactsClassDependenciesBeforeMarkingCells)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto *thread = context.thread();
    cl::ThreadState::ActivationScope activation(thread);
    cl::StackHeapRoot<cl::CodeObject> program(thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    auto make_class = [&](const wchar_t *name, cl::ClassObject *parent) {
        return thread->make_internal_raw<cl::ClassObject>(
            thread,
            cl::TValue<cl::String>(
                vm.get_or_create_interned_string_value(name)),
            2, parent, cl::NativeLayoutId::Instance);
    };
    cl::StackHeapRoot<cl::ClassObject> base(
        thread, make_class(L"Base", vm.object_class()));
    std::array<cl::ValidityCell *, 12> cells;
    for(auto &cell: cells)
    {
        auto *child = make_class(L"Child", base.get());
        cell =
            child->get_or_create_mro_shape_and_contents_validity_cell(thread);
    }
    ASSERT_EQ(cells.size(),
              base->attached_mro_shape_and_contents_validity_cell_count());
    cells[1]->invalidate();
    cells[9]->invalidate();
    cells[11]->invalidate();
    auto &cache = program->inline_caches.attribute_read_caches.emplace_back();
    cache.lookup_validity_cell = cells[9];

    // Inspect before sweep while the unmarked cells still have storage.
    struct Observation
    {
        cl::ValidityCell *uncached;
        cl::ValidityCell *cached;
        cl::ValidityCell *attached;
        bool observed = false;
    } observation{cells[11], cells[9], cells[10]};
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            if(!state.observed)
                EXPECT_EQ(nullptr,
                          cl::test::trace_survivor(marks, state.uncached));
            state.observed = true;
            state.cached = static_cast<cl::ValidityCell *>(
                cl::test::trace_survivor(marks, state.cached));
            state.attached = static_cast<cl::ValidityCell *>(
                cl::test::trace_survivor(marks, state.attached));
        },
        &observation);
    vm.safepoint_requests().request(cl::SafepointAction::Collection);
    auto result = thread->run_clovervm_code_object(program.get());
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    ASSERT_EQ(cl::Value::from_smi(42), result);
    ASSERT_TRUE(observation.observed);
    EXPECT_EQ(9u, base->attached_mro_shape_and_contents_validity_cell_count());
    ASSERT_NE(nullptr, observation.cached);
    ASSERT_NE(nullptr, observation.attached);
    ASSERT_EQ(observation.cached, cache.lookup_validity_cell);
    EXPECT_FALSE(cache.lookup_validity_cell->is_valid());
    EXPECT_TRUE(observation.attached->is_valid());
    base->invalidate_lookup_validity_cells();
    EXPECT_FALSE(observation.attached->is_valid());
}

TEST(GCCloverHeapAdapter, CollectionRetainsCacheTargetsUntilCleared)
{
    cl::test::VmTestContext context;
    auto &vm = context.vm();
    auto *thread = context.thread();
    cl::ThreadState::ActivationScope activation(thread);
    auto *program = context.compile_file(L"42\n");
    ASSERT_NE(nullptr, program);
    cl::StackRoot<cl::TValue<cl::CodeObject>> code(
        thread, cl::TValue<cl::CodeObject>::from_oop(program));
    // Keep both size classes partially occupied on a fresh heap. Only the
    // test allocates here, so the next reservations expose the swept holes.
    auto *heap_thread = vm.make_new_thread();
    auto make_cell = [&] {
        return heap_thread->make_internal_raw<cl::ValidityCell>(
            cl::ValidityCellDependencyMutability::Mutable);
    };
    auto make_function = [&] {
        return heap_thread->make_object_value<cl::Function>(
            code.value(), cl::Optional<cl::TValue<cl::String>>::none());
    };
    cl::StackHeapRoot<cl::ValidityCell> neighbor(thread, make_cell());
    cl::StackRoot<cl::TValue<cl::Function>> function_root(thread,
                                                          make_function());

    // Each family is the sole strong path to its cell. The function is
    // reachable only through the ordinary call entry.
    std::array<cl::ValidityCell *, 8> cells;
    for(auto &cell: cells)
        cell = make_cell();
    auto *function = make_function().extract();
    auto &caches = code.extract()->inline_caches;
    auto &call = caches.function_call_caches.emplace_back();
    call.guard = cl::CallTargetGuard::exact(function, cells[0]);
    call.function = function;
    call.code_object = code.extract();
    call.n_args = 0;
    caches.attribute_read_caches.emplace_back().lookup_validity_cell = cells[1];
    caches.attribute_mutation_caches.emplace_back().lookup_validity_cell =
        cells[2];
    caches.module_global_read_caches.emplace_back().lookup_validity_cell =
        cells[3];
    caches.module_global_mutation_caches.emplace_back().lookup_validity_cell =
        cells[4];
    caches.keyword_call_caches.emplace_back().guard =
        cl::CallTargetGuard::exact(function_root.extract(), cells[5]);
    caches.expanded_call_caches.emplace_back().guard =
        cl::CallTargetGuard::exact(function_root.extract(), cells[6]);
    caches.operator_caches.emplace_back().operand_lookup_validity_cells[0] =
        cells[7];

    for(bool valid: {true, false})
    {
        if(!valid)
            call.guard.validity_cell->invalidate();
        ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
            for(auto &cell: cells)
                cell = static_cast<cl::ValidityCell *>(
                    cl::test::trace_survivor(marks, cell));
            function = static_cast<cl::Function *>(
                cl::test::trace_survivor(marks, function));
        }));

        // Probe for premature reuse before dereferencing the guard.
        cl::ValidityCell *probe = make_cell();
        for(auto *cell: cells)
        {
            ASSERT_NE(nullptr, cell);
            ASSERT_NE(cell, probe);
        }
        ASSERT_NE(nullptr, function);
        ASSERT_NE(function, make_function().extract());

        // Check each repaired edge against the original target's survivor.
        ASSERT_EQ(cells[0], call.guard.validity_cell);
        EXPECT_EQ(cells[1],
                  caches.attribute_read_caches[0].lookup_validity_cell);
        EXPECT_EQ(cells[2],
                  caches.attribute_mutation_caches[0].lookup_validity_cell);
        EXPECT_EQ(cells[3],
                  caches.module_global_read_caches[0].lookup_validity_cell);
        EXPECT_EQ(cells[4],
                  caches.module_global_mutation_caches[0].lookup_validity_cell);
        EXPECT_EQ(cells[5], caches.keyword_call_caches[0].guard.validity_cell);
        EXPECT_EQ(cells[6], caches.expanded_call_caches[0].guard.validity_cell);
        EXPECT_EQ(cells[7],
                  caches.operator_caches[0].operand_lookup_validity_cells[0]);
        ASSERT_EQ(function, call.function);
        ASSERT_EQ(function, call.guard.identity);
        EXPECT_EQ(valid, call.guard.matches_exact(cl::Value::from_oop(function),
                                                  0, call.n_args));
    }

    caches.clear();
    ASSERT_TRUE(context.collect_at_safepoint([&](const auto &marks) {
        for(auto *cell: cells)
            EXPECT_EQ(nullptr, cl::test::trace_survivor(marks, cell));
        EXPECT_EQ(nullptr, cl::test::trace_survivor(marks, function));
    }));
    // Only stable size classes promise reuse of these exact holes.
    if(neighbor->is_non_moving())
    {
        for(auto *cell: cells)
            EXPECT_EQ(cell, make_cell());
    }
    if(function_root.extract()->is_non_moving())
        EXPECT_EQ(function, make_function().extract());
}

TEST(GCCloverHeapAdapter, SafepointTracesInitializedInstanceSlots)
{
    cl::test::VmTestContext context;
    cl::VirtualMachine &vm = context.vm();
    cl::ThreadState &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);

    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    constexpr uint32_t inline_capacity = 7;
    auto class_name =
        vm.get_or_create_interned_string_value(L"PartialInstance");
    auto first_name = vm.get_or_create_interned_string_value(L"first");
    auto second_name = vm.get_or_create_interned_string_value(L"second");
    auto *cls = thread.make_internal_raw<cl::ClassObject>(
        &thread, class_name, inline_capacity, vm.object_class(),
        cl::NativeLayoutId::Instance);
    auto *instance = thread.make_internal_raw<cl::Instance>(cls);
    cl::StackRoot<> cell(&thread, cl::Value::from_oop(instance));

    auto deleted = cl::test::make_stable_test_code(thread);
    cl::Value survivor = cl::test::make_stable_test_code(thread).raw_value();
    ASSERT_TRUE(instance
                    ->set_own_property(context.thread(), first_name,
                                       deleted.raw_value())
                    .value());
    ASSERT_TRUE(
        instance->set_own_property(context.thread(), second_name, survivor)
            .value());
    ASSERT_TRUE(instance->delete_own_property(context.thread(), first_name));
    ASSERT_EQ(2u, instance->property_slot_count());
    ASSERT_TRUE(instance->inline_slot_base()[0].is_not_present());
    ASSERT_EQ(survivor, instance->inline_slot_base()[1]);

    struct Observation
    {
        cl::Instance *instance;
        cl::Value survivor;
        cl::HeapObject *deleted;
        unsigned polls = 0;
    } observation{instance, survivor, deleted.extract()};
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            ++state.polls;
            state.instance = static_cast<cl::Instance *>(
                cl::test::trace_survivor(marks, state.instance));
            ASSERT_NE(nullptr, state.instance);
            EXPECT_TRUE(marks.is_marked(state.survivor.as.ptr));
            if(state.polls == 1)
                EXPECT_FALSE(marks.is_marked(state.deleted));
            EXPECT_TRUE(state.instance->inline_slot_base()[0].is_not_present());
            EXPECT_EQ(state.survivor, state.instance->inline_slot_base()[1]);

            cl::NativeLayoutInfo info = cl::native_layout_info(state.instance);
            EXPECT_EQ(sizeof(cl::Instance) +
                          inline_capacity * sizeof(cl::Value),
                      info.allocated_size);
            EXPECT_EQ(sizeof(cl::Instance) + 2 * sizeof(cl::Value),
                      info.copy_size);

            size_t visited = 0;
            cl::visit_strong_reference_slots(
                state.instance, [&](cl::HeapReferenceSlot) { ++visited; });
            EXPECT_EQ(cl::InlineSlotObject::native_static_reference_count() + 2,
                      visited);
        },
        &observation);
    vm.safepoint_requests().request(cl::SafepointAction::Collection);
    cl::Value result = thread.run_clovervm_code_object(program.get());
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);

    EXPECT_EQ(cl::Value::from_smi(42), result);
    EXPECT_GT(observation.polls, 0u);
    ASSERT_NE(nullptr, observation.instance);
    EXPECT_EQ(cl::Value::from_oop(observation.instance), cell.value());
}

TEST(GCCloverHeapAdapter, SafepointTracesShapeTransitions)
{
    cl::test::VmTestContext context;
    cl::VirtualMachine &vm = context.vm();
    cl::ThreadState &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);

    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    cl::TValue<cl::String> class_name =
        vm.get_or_create_interned_string_value(L"ShapeTrace");
    cl::ClassObject *cls = thread.make_internal_raw<cl::ClassObject>(
        &thread, class_name, 2, vm.object_class(),
        cl::NativeLayoutId::Instance);
    cl::TValue<cl::String> latent_name =
        thread.make_object_value<cl::String>(L"trace-latent");
    cl::TValue<cl::String> added_name =
        thread.make_object_value<cl::String>(L"trace-added");
    cl::Shape *ancestor = thread.make_internal_raw<cl::Shape>(
        cl::TValue<cl::ClassObject>::from_oop(cls), nullptr, 0, 0, 2,
        cl::shape_flag(cl::ShapeFlag::None), 0);
    cl::Shape *predecessor = ancestor->derive_transition(
        &thread, latent_name, cl::ShapeTransitionVerb::Add,
        cl::descriptor_flag(cl::DescriptorFlag::StableSlot));
    cl::Shape *middle = predecessor->derive_transition(
        &thread, latent_name, cl::ShapeTransitionVerb::Delete);
    cl::Shape *successor = middle->derive_transition(
        &thread, added_name, cl::ShapeTransitionVerb::Add);
    ASSERT_EQ(predecessor, middle->get_previous_shape());
    ASSERT_TRUE(
        middle->lookup_descriptor_including_latent(latent_name).is_latent());
    ASSERT_TRUE(
        successor->lookup_descriptor_including_latent(latent_name).is_latent());
    ASSERT_EQ(successor, middle->lookup_transition(
                             added_name, cl::ShapeTransitionVerb::Add));

    // Stack roots are visited newest first. The FIFO scan encounters
    // middle's weak backlink before the ancestor's strong transition.
    cl::StackHeapRoot<cl::Shape> ancestor_root(&thread, ancestor);
    cl::StackHeapRoot<cl::Shape> cell(&thread, middle);
    struct Observation
    {
        cl::Shape *middle;
        cl::ClassObject *cls;
        cl::TValue<cl::String> latent_name;
        cl::TValue<cl::String> added_name;
        cl::Shape *successor;
        cl::Shape *predecessor;
        bool retained = true;
        unsigned polls = 0;
    } observation{middle, cls, latent_name, added_name, successor, predecessor};
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            ++state.polls;
            EXPECT_TRUE(marks.is_marked(state.middle));
            state.cls = static_cast<cl::ClassObject *>(
                cl::test::trace_survivor(marks, state.cls));
            ASSERT_NE(nullptr, state.cls);
            EXPECT_EQ(state.cls, state.middle->get_class());
            EXPECT_TRUE(marks.is_marked(state.successor));
            // Follow both names before the source heap is retired. Only the
            // shape graph should keep these non-interned strings alive.
            cl::HeapObject *latent =
                cl::test::trace_survivor(marks, state.latent_name.extract());
            cl::HeapObject *added =
                cl::test::trace_survivor(marks, state.added_name.extract());
            state.latent_name = state.middle->get_property_name(0);
            state.added_name = state.successor->get_property_name(0);
            ASSERT_NE(nullptr, latent);
            ASSERT_NE(nullptr, added);
            ASSERT_EQ(latent, state.latent_name.extract());
            ASSERT_EQ(added, state.added_name.extract());
            EXPECT_EQ(state.retained, marks.is_marked(state.predecessor));
            EXPECT_EQ(state.retained ? state.predecessor : nullptr,
                      state.middle->get_previous_shape());
            EXPECT_EQ(state.middle, state.successor->get_previous_shape());
            EXPECT_TRUE(
                state.middle
                    ->lookup_descriptor_including_latent(state.latent_name)
                    .is_latent());
            EXPECT_EQ(state.successor,
                      state.middle->lookup_transition(
                          state.added_name, cl::ShapeTransitionVerb::Add));
        },
        &observation);
    auto check_at_poll = [&] {
        observation.polls = 0;
        vm.safepoint_requests().request(cl::SafepointAction::Collection);
        EXPECT_EQ(cl::Value::from_smi(42),
                  thread.run_clovervm_code_object(program.get()));
        EXPECT_GT(observation.polls, 0u);
        EXPECT_EQ(middle, cell.get());
    };
    check_at_poll();
    ancestor_root = nullptr;
    observation.retained = false;
    // Observe the cleared backlink while the dead predecessor still exists.
    check_at_poll();
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    EXPECT_EQ(nullptr, middle->get_previous_shape());
}

TEST(GCCloverHeapAdapter, SafepointTracesReplacementListBacking)
{
    cl::test::VmTestContext context;
    cl::VirtualMachine &vm = context.vm();
    cl::ThreadState &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);

    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    auto *list = thread.make_object_raw<cl::List>();
    list->reserve(&thread, 2);
    const std::array values{
        cl::test::make_stable_test_code(thread).raw_value(),
        cl::test::make_stable_test_code(thread).raw_value()};
    for(cl::Value value: values)
        list->append(&thread, value);

    auto find_backing = [list] {
        cl::ValueArrayBacking *backing = nullptr;
        cl::visit_strong_reference_slots(list, [&](cl::HeapReferenceSlot slot) {
            cl::HeapObject *target = slot.load_pointer();
            if(target != nullptr && target->native_layout_id() ==
                                        cl::NativeLayoutId::ValueArrayBacking)
            {
                EXPECT_EQ(nullptr, backing);
                backing = static_cast<cl::ValueArrayBacking *>(target);
            }
        });
        return backing;
    };
    cl::ValueArrayBacking *retired(find_backing());
    ASSERT_NE(nullptr, retired);
    constexpr size_t replacement_capacity = 8;
    list->reserve(&thread, replacement_capacity);
    cl::ValueArrayBacking *replacement = find_backing();
    ASSERT_NE(nullptr, replacement);
    ASSERT_NE(retired, replacement);

    cl::StackHeapRoot<cl::List> cell(&thread, list);
    struct Observation
    {
        cl::List *list;
        cl::ValueArrayBacking *replacement;
        cl::ValueArrayBacking *retired;
        std::array<cl::Value, 2> values;
        unsigned polls = 0;
    } observation{list, replacement, retired, values};
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
            auto &state = *static_cast<Observation *>(opaque);
            ++state.polls;
            state.list = static_cast<cl::List *>(
                cl::test::trace_survivor(marks, state.list));
            state.replacement = static_cast<cl::ValueArrayBacking *>(
                cl::test::trace_survivor(marks, state.replacement));
            ASSERT_NE(nullptr, state.list);
            ASSERT_NE(nullptr, state.replacement);
            if(state.polls == 1)
                EXPECT_EQ(nullptr,
                          cl::test::trace_survivor(marks, state.retired));
            ASSERT_EQ(state.values.size(), state.list->size());
            for(size_t index = 0; index < state.values.size(); ++index)
            {
                EXPECT_TRUE(marks.is_marked(state.values[index].as.ptr))
                    << "list item " << index;
                EXPECT_EQ(state.values[index],
                          state.list->item_unchecked(index));
            }

            size_t visited = 0;
            cl::visit_strong_reference_slots(
                state.replacement, [&](cl::HeapReferenceSlot) { ++visited; });
            EXPECT_EQ(size_t{replacement_capacity}, visited);
            constexpr size_t expected_extent =
                CL_OFFSETOF(cl::ValueArrayBacking, elements) +
                replacement_capacity * sizeof(cl::Value);
            cl::NativeLayoutInfo info =
                cl::native_layout_info(state.replacement);
            EXPECT_EQ(expected_extent, info.allocated_size);
            EXPECT_EQ(expected_extent, info.copy_size);
        },
        &observation);
    vm.safepoint_requests().request(cl::SafepointAction::Collection);
    cl::Value result = thread.run_clovervm_code_object(program.get());
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);

    EXPECT_EQ(cl::Value::from_smi(42), result);
    EXPECT_GT(observation.polls, 0u);
    EXPECT_EQ(observation.list, cell.get());
}

TEST(GCCloverHeapAdapter, SafepointTracesInstanceOverflowSlotGrowth)
{
    cl::test::VmTestContext context;
    cl::VirtualMachine &vm = context.vm();
    cl::ThreadState &thread = *context.thread();
    cl::ThreadState::ActivationScope activation(&thread);

    cl::StackHeapRoot<cl::CodeObject> program(&thread,
                                              context.compile_file(L"42\n"));
    ASSERT_NE(nullptr, program.get());
    ASSERT_FALSE(vm.clover_function_entry_adapter(&thread, 0).has_exception());

    auto class_name = vm.get_or_create_interned_string_value(L"OverflowTrace");
    auto *cls = thread.make_internal_raw<cl::ClassObject>(
        &thread, class_name, 1, vm.object_class(),
        cl::NativeLayoutId::Instance);
    cl::StackHeapRoot<cl::Instance> cell(
        &thread, thread.make_internal_raw<cl::Instance>(cls));

    const std::array names{
        vm.get_or_create_interned_string_value(L"inline_property"),
        vm.get_or_create_interned_string_value(L"first_spill"),
        vm.get_or_create_interned_string_value(L"second_spill"),
        vm.get_or_create_interned_string_value(L"third_spill"),
        vm.get_or_create_interned_string_value(L"fourth_spill"),
        vm.get_or_create_interned_string_value(L"fifth_spill")};
    std::array<cl::Value, names.size()> values{};
    auto add_property = [&](size_t index) {
        values[index] = cl::test::make_stable_test_code(thread).raw_value();
        return cell.get()
            ->set_own_property(context.thread(), names[index], values[index])
            .value();
    };

    struct Observation
    {
        cl::Instance *instance;
        cl::OverflowSlots *backing;
        cl::OverflowSlots *retired;
        std::span<const cl::Value> values;
        unsigned polls = 0;
    };
    auto check_at_poll = [&](size_t property_count,
                             cl::OverflowSlots *retired) {
        Observation observation{cell.get(), cell.get()->overflow_storage.get(),
                                retired,
                                std::span(values).first(property_count)};
        vm.set_safepoint_trace_observer_for_testing(
            [](void *opaque, const cl::gc::CloverHeapAdapter &marks) {
                auto &state = *static_cast<Observation *>(opaque);
                ++state.polls;
                state.instance = static_cast<cl::Instance *>(
                    cl::test::trace_survivor(marks, state.instance));
                state.backing = static_cast<cl::OverflowSlots *>(
                    cl::test::trace_survivor(marks, state.backing));
                ASSERT_NE(nullptr, state.instance);
                ASSERT_NE(nullptr, state.backing);
                if(state.polls == 1 && state.retired != nullptr)
                    EXPECT_EQ(nullptr,
                              cl::test::trace_survivor(marks, state.retired));
                EXPECT_EQ(state.backing,
                          state.instance->overflow_storage.get());
                EXPECT_EQ(state.values.size() - 1, state.backing->get_size());
                for(size_t index = 0; index < state.values.size(); ++index)
                    EXPECT_TRUE(marks.is_marked(state.values[index].as.ptr))
                        << "property " << index;
            },
            &observation);
        vm.safepoint_requests().request(cl::SafepointAction::Collection);
        cl::Value result = thread.run_clovervm_code_object(program.get());
        vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
        EXPECT_EQ(cl::Value::from_smi(42), result);
        EXPECT_GT(observation.polls, 0u);
        EXPECT_EQ(observation.instance, cell.get());
        for(size_t index = 0; index < property_count; ++index)
            EXPECT_EQ(values[index],
                      cell.get()->get_own_property(names[index]));
    };

    ASSERT_TRUE(add_property(0));
    ASSERT_EQ(nullptr, cell.get()->overflow_storage.get());
    ASSERT_TRUE(add_property(1));
    // Keep the first backing allocated across replacement for the negative mark
    // check.
    cl::OverflowSlots *first(cell.get()->overflow_storage.get());
    ASSERT_NE(nullptr, first);
    ASSERT_EQ(4u, first->get_capacity());
    check_at_poll(2, nullptr);
    first = cell.get()->overflow_storage.get();

    for(size_t index = 2; index < 5; ++index)
    {
        ASSERT_TRUE(add_property(index));
        ASSERT_EQ(first, cell.get()->overflow_storage.get());
    }
    ASSERT_TRUE(add_property(5));
    cl::OverflowSlots *replacement = cell.get()->overflow_storage.get();
    ASSERT_NE(nullptr, replacement);
    ASSERT_NE(first, replacement);
    ASSERT_EQ(8u, replacement->get_capacity());
    EXPECT_EQ(1u, cell.get()->property_slot_count());
    check_at_poll(names.size(), first);
}

TEST(GCCloverHeapAdapter, OverflowGrowthTracesLastSlotBeyondUint16)
{
    using namespace cl;
    test::VmTestContext context;
    ThreadState *thread = context.thread();
    ThreadState::ActivationScope activation(thread);
    auto &vm = context.vm();
    auto name = vm.get_or_create_interned_string_value(L"WideOverflow");
    auto *cls = thread->make_internal_raw<ClassObject>(
        thread, name, 0, vm.object_class(), NativeLayoutId::Instance);
    StackRoot<TValue<Instance>> instance(
        thread, thread->make_internal_value<Instance>(cls));

    // Exercise real backing growth without constructing a long transition
    // chain.
    auto grow = [&](int32_t frontier) {
        auto *shape = thread->make_internal_raw<Shape>(
            TValue<ClassObject>::from_oop(cls), nullptr, frontier, 0, 0,
            shape_flag(ShapeFlag::None), 0);
        instance.extract()->set_shape(thread, shape);
        return instance.extract()->overflow_storage.get();
    };
    auto *first = grow(32768);
    ASSERT_EQ(32768u, first->get_capacity());
    first->set(thread, 32767, Value::from_smi(42));
    auto *backing = grow(65536);
    ASSERT_NE(first, backing);
    ASSERT_EQ(65536u, backing->get_capacity());
    EXPECT_EQ(Value::from_smi(42), backing->get(32767));
    auto span = native_layout_info(backing).strong_span;
    ASSERT_TRUE(span.has_value());
    ASSERT_EQ(65536u, span->value_count);

    struct Observation
    {
        CodeObject *child;
        bool marked = false;
    } observation{test::make_stable_test_code(*thread).extract()};
    backing->set(thread, 65535, Value::from_oop(observation.child));
    vm.set_safepoint_trace_observer_for_testing(
        [](void *opaque, const gc::CloverHeapAdapter &marks) {
            auto &observed = *static_cast<Observation *>(opaque);
            observed.marked = marks.is_marked(observed.child);
        },
        &observation);
    bool collected = context.collect_at_safepoint();
    vm.set_safepoint_trace_observer_for_testing(nullptr, nullptr);
    ASSERT_TRUE(collected);
    ASSERT_TRUE(observation.marked);
    Value last = instance.extract()->overflow_storage.get()->get(65535);
    ASSERT_EQ(Value::from_oop(observation.child), last);
    EXPECT_TRUE(has_native_layout<CodeObject>(last));
}
