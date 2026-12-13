#include "gc/tracing_collector.h"
#include "gc_test_heap.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace cl::gc::test
{
    namespace
    {
        static_assert(
            !std::is_copy_constructible_v<TracingCollector<TestHeapAdapter>>);
        static_assert(
            !std::is_move_constructible_v<TracingCollector<TestHeapAdapter>>);
        using Collection = TracingCollector<TestHeapAdapter>;
        static_assert(
            std::is_nothrow_constructible_v<Collection, TestHeapAdapter &>);
        static_assert(noexcept(
            std::declval<Collection &>().add_root(std::declval<TestSlot>())));
        static_assert(noexcept(std::declval<Collection &>().drain()));
        static_assert(noexcept(std::declval<Collection &>().add_weak_root(
            std::declval<TestHeapAdapter::WeakUnit>())));
        static_assert(noexcept(std::declval<Collection &>().finish()));

        TestObject *pointer(const TestCell &cell)
        {
            auto value = std::get_if<TestObject *>(&cell.contents);
            return value == nullptr ? nullptr : *value;
        }

        void expect_evacuation(TestHeap &heap, std::span<TestCell> roots,
                               TestCollectionKind kind)
        {
            auto collected = [&](TestObject *object) {
                switch(object->storage)
                {
                    case TestStorage::Source:
                        return kind == TestCollectionKind::Full ||
                               object->generation == TestGeneration::Young;
                    case TestStorage::NonMoving:
                    case TestStorage::StableDestination:
                        return kind == TestCollectionKind::Full;
                    case TestStorage::OrdinaryDestination:
                        return false;
                }
                std::abort();
            };
            auto moving = [&](TestObject *object) {
                return object->storage == TestStorage::Source &&
                       collected(object);
            };
            std::vector<TestCell> original_roots(roots.begin(), roots.end());
            // Independent fixed-point oracle over the original fixture graph:
            // no adapter enumeration, forwarding, marks, or worklist state.
            std::unordered_set<TestObject *> live;
            auto include = [&](const TestCell &cell) {
                TestObject *object = pointer(cell);
                return object != nullptr && collected(object) &&
                       live.insert(object).second;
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
                    if(!live.contains(object.get()))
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

            std::vector<TestObject> originals;
            for(const auto &object: heap.objects())
            {
                originals.push_back(*object);
            }
            TestHeapAdapter adapter(heap, kind);
            ScanCounts scans;
            TracingCollector collection(adapter, ScanObserver{scans});
            for(TestCell &root: roots)
            {
                collection.add_root(TestSlot(root));
            }
            collection.drain();

            std::unordered_set<TestObject *> destinations;
            std::unordered_set<TestObject *> canonical_live;
            auto canonical = [&](TestObject *object) {
                return moving(object) ? adapter.forwarded_to(object) : object;
            };
            for(const auto &object: heap.objects())
            {
                TestObject *copy = moving(object.get())
                                       ? adapter.forwarded_to(object.get())
                                       : nullptr;
                if(live.contains(object.get()))
                {
                    TestObject *current = canonical(object.get());
                    ASSERT_NE(nullptr, current);
                    EXPECT_TRUE(canonical_live.insert(current).second);
                    EXPECT_TRUE(adapter.is_marked(current));
                    EXPECT_EQ(1u, scans[current]);
                    if(moving(object.get()))
                    {
                        EXPECT_TRUE(destinations.insert(copy).second);
                        EXPECT_EQ(kind == TestCollectionKind::Full &&
                                      object->preferred_destination ==
                                          EvacuationDestination::Stable,
                                  adapter.is_selected(copy));
                        EXPECT_EQ(object->logical_identity,
                                  copy->logical_identity);
                        EXPECT_EQ(TestHeaderKind::Normal, copy->header.kind);
                        EXPECT_EQ(object->preferred_destination ==
                                          EvacuationDestination::Stable
                                      ? TestStorage::StableDestination
                                      : TestStorage::OrdinaryDestination,
                                  copy->storage);
                        EXPECT_EQ(TestGeneration::Old, copy->generation);
                    }
                }
                else
                {
                    EXPECT_EQ(nullptr, copy);
                }
                bool live_in_place =
                    !moving(object.get()) && live.contains(object.get());
                EXPECT_EQ(live_in_place, adapter.is_marked(object.get()));
                EXPECT_EQ(live_in_place ? 1u : 0u, scans[object.get()]);
            }
            auto copied_count = [&] {
                return heap.destination_object_count(
                           EvacuationDestination::Ordinary) +
                       heap.destination_object_count(
                           EvacuationDestination::Stable);
            };
            EXPECT_EQ(destinations.size(), copied_count());

            auto expect_cell = [&](const TestCell &before,
                                   const TestCell &after) {
                TestObject *source = pointer(before);
                if(source == nullptr || !moving(source))
                {
                    EXPECT_EQ(before, after);
                    return;
                }
                ASSERT_TRUE(live.contains(source));
                EXPECT_EQ(adapter.forwarded_to(source), pointer(after));
                ASSERT_NE(nullptr, pointer(after));
                EXPECT_NE(TestStorage::Source, pointer(after)->storage);
            };
            for(size_t idx = 0; idx < roots.size(); ++idx)
            {
                expect_cell(original_roots[idx], roots[idx]);
            }
            size_t idx = 0;
            for(const auto &object: heap.objects())
            {
                const TestObject &original = originals[idx++];
                // Only live NonMoving owners may have input payloads repaired
                // in place. Moving sources and all untraced inputs stay intact.
                if(moving(object.get()) || !live.contains(object.get()))
                {
                    EXPECT_EQ(original.strong_cells, object->strong_cells);
                    EXPECT_EQ(original.weak_cells, object->weak_cells);
                    EXPECT_EQ(original.weak_entries, object->weak_entries);
                }
                EXPECT_EQ(original.generation, object->generation);
                EXPECT_EQ(original.storage, object->storage);
                if(!live.contains(object.get()))
                {
                    continue;
                }
                TestObject *current = canonical(object.get());
                ASSERT_EQ(original.strong_cells.size(),
                          current->strong_cells.size());
                for(size_t cell = 0; cell < original.strong_cells.size();
                    ++cell)
                {
                    expect_cell(original.strong_cells[cell],
                                current->strong_cells[cell]);
                }
                // Early weak repair can follow existing forwarding, but cannot
                // clear an unresolved collected target before strong closure.
                ASSERT_EQ(original.weak_cells.size(),
                          current->weak_cells.size());
                for(size_t weak = 0; weak < original.weak_cells.size(); ++weak)
                {
                    const TestCell &before = original.weak_cells[weak];
                    const TestCell &after = current->weak_cells[weak];
                    TestObject *target = pointer(before);
                    TestObject *forwarded = target != nullptr && moving(target)
                                                ? adapter.forwarded_to(target)
                                                : nullptr;
                    EXPECT_TRUE(after == before ||
                                (forwarded != nullptr &&
                                 after == TestCell::reference(forwarded)));
                }
            }
            // Both original and canonical roots may be supplied again without
            // copying or scanning either kind of live object twice.
            for(TestCell &root: roots)
            {
                collection.add_root(TestSlot(root));
            }
            for(TestCell &root: original_roots)
            {
                collection.add_root(TestSlot(root));
            }
            collection.drain();
            for(TestObject *current: canonical_live)
            {
                EXPECT_EQ(1u, scans[current]);
            }
            EXPECT_EQ(destinations.size(), copied_count());
            collection.finish();
            idx = 0;
            for(const auto &object: heap.objects())
            {
                const TestObject &original = originals[idx++];
                if(!live.contains(object.get()))
                {
                    continue;
                }
                TestObject *current = canonical(object.get());
                EXPECT_EQ(1u, scans[current]);
                ASSERT_EQ(original.weak_cells.size(),
                          current->weak_cells.size());
                for(size_t weak = 0; weak < original.weak_cells.size(); ++weak)
                {
                    TestCell expected = original.weak_cells[weak];
                    TestObject *target = pointer(expected);
                    if(target != nullptr && collected(target))
                    {
                        expected = TestCell::reference(live.contains(target)
                                                           ? canonical(target)
                                                           : nullptr);
                    }
                    EXPECT_EQ(expected, current->weak_cells[weak]);
                }
                if(moving(object.get()))
                {
                    EXPECT_EQ(original.strong_cells, object->strong_cells);
                    EXPECT_EQ(original.weak_cells, object->weak_cells);
                    EXPECT_EQ(original.weak_entries, object->weak_entries);
                }
            }
        }

        class NullCopyAdapter : public TestHeapAdapter
        {
        public:
            using TestHeapAdapter::TestHeapAdapter;
            Object *copy_object(Object *) { return nullptr; }
        };
    }  // namespace

    TEST(GCTracingCollector,
         StrongEdgesRespectSelectionRootOrderAndIndependentPlacement)
    {
        enum class RootOrder
        {
            OwnerFirst,
            BackingFirst
        };
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
            for(auto owner_generation:
                {TestGeneration::Young, TestGeneration::Old})
                for(auto backing_generation:
                    {TestGeneration::Young, TestGeneration::Old})
                    for(auto order:
                        {RootOrder::OwnerFirst, RootOrder::BackingFirst})
                        for(auto owner_destination:
                            {EvacuationDestination::Ordinary,
                             EvacuationDestination::Stable})
                            for(auto backing_destination:
                                {EvacuationDestination::Ordinary,
                                 EvacuationDestination::Stable})
                            {
                                SCOPED_TRACE(static_cast<int>(kind));
                                SCOPED_TRACE(
                                    static_cast<int>(owner_generation));
                                SCOPED_TRACE(
                                    static_cast<int>(backing_generation));
                                SCOPED_TRACE(static_cast<int>(order));
                                SCOPED_TRACE(
                                    static_cast<int>(owner_destination));
                                SCOPED_TRACE(
                                    static_cast<int>(backing_destination));
                                TestHeap heap(1);
                                TestObject *owner = heap.make_object();
                                TestObject *backing = heap.make_object();
                                owner->strong_cells = {
                                    TestCell::reference(backing)};
                                backing->strong_cells = {
                                    TestCell::immediate(73)};
                                owner->generation = owner_generation;
                                backing->generation = backing_generation;
                                owner->preferred_destination =
                                    owner_destination;
                                backing->preferred_destination =
                                    backing_destination;
                                bool owner_selected =
                                    kind == TestCollectionKind::Full ||
                                    owner_generation == TestGeneration::Young;
                                bool backing_selected =
                                    kind == TestCollectionKind::Full ||
                                    backing_generation == TestGeneration::Young;
                                TestHeapAdapter adapter(heap, kind);
                                ScanCounts scans;
                                TracingCollector collection(
                                    adapter, ScanObserver{scans});
                                TestCell owner_root =
                                    TestCell::reference(owner);
                                TestCell backing_root =
                                    TestCell::reference(backing);
                                auto add_owner = [&] {
                                    collection.add_root(TestSlot(owner_root));
                                };
                                auto add_backing = [&] {
                                    if(!owner_selected)
                                    {
                                        // Supply the old owner's actual
                                        // remembered slot. Rooting its target
                                        // alone cannot repair this cell.
                                        collection.add_root(
                                            TestSlot(owner->strong_cells[0]));
                                    }
                                    collection.add_root(TestSlot(backing_root));
                                };
                                switch(order)
                                {
                                    case RootOrder::OwnerFirst:
                                        add_owner();
                                        add_backing();
                                        break;
                                    case RootOrder::BackingFirst:
                                        add_backing();
                                        add_owner();
                                        break;
                                }
                                collection.finish();
                                TestObject *owner_result = pointer(owner_root);
                                TestObject *backing_result =
                                    pointer(backing_root);
                                EXPECT_EQ(
                                    backing_result,
                                    pointer(owner_result->strong_cells[0]));
                                EXPECT_EQ(TestCell::immediate(73),
                                          backing_result->strong_cells[0]);
                                EXPECT_EQ(owner_generation, owner->generation);
                                EXPECT_EQ(backing_generation,
                                          backing->generation);
                                for(TestObject *source: {owner, backing})
                                {
                                    bool selected = source == owner
                                                        ? owner_selected
                                                        : backing_selected;
                                    TestObject *result = source == owner
                                                             ? owner_result
                                                             : backing_result;
                                    if(selected)
                                    {
                                        EXPECT_NE(source, result);
                                        EXPECT_TRUE(
                                            adapter.is_selected(source));
                                        EXPECT_TRUE(adapter.is_movable(source));
                                        EXPECT_EQ(result,
                                                  adapter.forwarded_to(source));
                                        EXPECT_EQ(TestGeneration::Old,
                                                  result->generation);
                                        EXPECT_EQ(
                                            kind == TestCollectionKind::Full &&
                                                source->preferred_destination ==
                                                    EvacuationDestination::
                                                        Stable,
                                            adapter.is_selected(result));
                                        EXPECT_EQ(
                                            source->preferred_destination ==
                                                    EvacuationDestination::
                                                        Stable
                                                ? TestStorage::StableDestination
                                                : TestStorage::
                                                      OrdinaryDestination,
                                            result->storage);
                                        EXPECT_EQ(1u, scans[result]);
                                    }
                                    else
                                    {
                                        EXPECT_EQ(source, result);
                                        EXPECT_FALSE(
                                            adapter.is_selected(source));
                                        EXPECT_EQ(TestHeaderKind::Normal,
                                                  source->header.kind);
                                        EXPECT_EQ(0u, scans[source]);
                                    }
                                }
                                for(auto destination:
                                    {EvacuationDestination::Ordinary,
                                     EvacuationDestination::Stable})
                                {
                                    EXPECT_EQ(size_t(owner_selected &&
                                                     owner_destination ==
                                                         destination) +
                                                  size_t(backing_selected &&
                                                         backing_destination ==
                                                             destination),
                                              heap.destination_object_count(
                                                  destination));
                                }
                            }
    }

    TEST(GCTracingCollector,
         ReportsCopyBeforeForwardingAndScanOnceForAliasedRoots)
    {
        struct Observer
        {
            TestObject *source;
            TestObject *&copy;
            size_t &scans;

            void on_copy(TestObject *from, TestObject *to) const
            {
                EXPECT_EQ(source, from);
                EXPECT_EQ(TestHeaderKind::Normal, from->header.kind);
                EXPECT_EQ(nullptr, copy);
                copy = to;
            }

            void on_scan(TestObject *object) const
            {
                EXPECT_EQ(copy, object);
                EXPECT_EQ(copy, source->header.target);
                ++scans;
            }
        };

        TestHeap heap;
        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        TestObject *source = heap.make_object();
        TestCell first = TestCell::reference(source);
        TestCell second = first;
        TestObject *copy = nullptr;
        size_t scans = 0;
        TracingCollector collection(adapter, Observer{source, copy, scans});
        collection.add_root(TestSlot(first));
        ASSERT_NE(nullptr, copy);
        EXPECT_EQ(copy, pointer(first));
        collection.add_root(TestSlot(second));
        EXPECT_EQ(copy, pointer(second));
        EXPECT_EQ(0u, scans);
        collection.finish();
        EXPECT_EQ(1u, scans);
    }

    TEST(GCTracingCollector, ChildIsDiscoveredOnlyWhenOwnerIsScanned)
    {
        TestHeap heap(1);
        TestObject *owner = heap.make_object();
        TestObject *backing = heap.make_object();
        owner->strong_cells = {TestCell::reference(backing)};
        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        ScanCounts scans;
        TracingCollector collection(adapter, ScanObserver{scans});
        TestCell root = TestCell::reference(owner);
        collection.add_root(TestSlot(root));
        ASSERT_NE(nullptr, adapter.forwarded_to(owner));
        EXPECT_EQ(nullptr, adapter.forwarded_to(backing));
        EXPECT_EQ(
            1u, heap.destination_object_count(EvacuationDestination::Ordinary));
        collection.finish();
        ASSERT_NE(nullptr, adapter.forwarded_to(backing));
        EXPECT_EQ(adapter.forwarded_to(backing),
                  pointer(pointer(root)->strong_cells[0]));
        EXPECT_EQ(1u, scans[adapter.forwarded_to(backing)]);
    }

    TEST(GCTracingCollector, RootedBackingDoesNotRetainItsUnreachableOwner)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap;
            TestObject *owner = heap.make_object();
            TestObject *backing = heap.make_object();
            owner->strong_cells = {TestCell::reference(backing)};
            TestHeapAdapter adapter(heap, kind);
            ScanCounts scans;
            TracingCollector collection(adapter, ScanObserver{scans});
            TestCell root = TestCell::reference(backing);
            collection.add_root(TestSlot(root));
            collection.finish();
            EXPECT_EQ(nullptr, adapter.forwarded_to(owner));
            EXPECT_EQ(pointer(root), adapter.forwarded_to(backing));
            EXPECT_EQ(1u, scans[pointer(root)]);
            EXPECT_EQ(1u, heap.destination_object_count(
                              EvacuationDestination::Ordinary));
        }
    }

    TEST(GCTracingCollector, StableOwnerIsNotCopiedEvenInFullSelection)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap;
            TestObject *owner = heap.make_non_moving_object();
            TestObject *backing = heap.make_object();
            owner->strong_cells = {TestCell::reference(backing)};
            TestHeapAdapter adapter(heap, kind);
            ScanCounts scans;
            TracingCollector collection(adapter, ScanObserver{scans});
            TestCell root = TestCell::reference(owner);
            collection.add_root(TestSlot(root));
            // Full traces the owner itself. A minor collection still needs
            // its actual remembered slot rather than an extra root copy.
            if(kind == TestCollectionKind::YoungOnly)
            {
                collection.add_root(TestSlot(owner->strong_cells[0]));
            }
            collection.finish();
            EXPECT_EQ(owner, pointer(root));
            EXPECT_FALSE(adapter.is_movable(owner));
            EXPECT_EQ(kind == TestCollectionKind::Full ? 1u : 0u, scans[owner]);
            EXPECT_EQ(adapter.forwarded_to(backing),
                      pointer(owner->strong_cells[0]));
            EXPECT_EQ(1u, heap.destination_object_count(
                              EvacuationDestination::Ordinary));
        }
    }

    TEST(GCTracingCollector, OldWeakTargetsFollowCollectionSelection)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap;
            TestObject *target = heap.make_object();
            target->generation = TestGeneration::Old;
            TestCell weak = TestCell::reference(target);
            TestHeapAdapter adapter(heap, kind);
            TracingCollector<TestHeapAdapter> collection(adapter);
            collection.add_weak_root(
                TestHeapAdapter::WeakUnit::bind<repair_test_weak_field>(weak));
            collection.finish();
            EXPECT_EQ(TestCell::reference(
                          kind == TestCollectionKind::Full ? nullptr : target),
                      weak);
            EXPECT_EQ(TestHeaderKind::Normal, target->header.kind);
            EXPECT_EQ(0u, heap.destination_object_count(
                              EvacuationDestination::Ordinary));
        }
    }

    TEST(GCTracingCollector,
         SelectedSourceRetirementPreservesOldAndStableRecords)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap;
            TestObject *young = heap.make_object();
            TestObject *old = heap.make_object();
            old->generation = TestGeneration::Old;
            TestObject *stable = heap.make_non_moving_object();
            TestHeapAdapter adapter(heap, kind);
            TracingCollector<TestHeapAdapter> collection(adapter);
            TestCell root = TestCell::reference(young);
            collection.add_root(TestSlot(root));
            collection.finish();
            heap.discard_source_storage(kind);
            if(kind == TestCollectionKind::YoungOnly)
            {
                ASSERT_EQ(2u, heap.objects().size());
                EXPECT_EQ(old, heap.objects()[0].get());
                EXPECT_EQ(stable, heap.objects()[1].get());
            }
            else
            {
                ASSERT_EQ(1u, heap.objects().size());
                EXPECT_EQ(stable, heap.objects()[0].get());
            }
            EXPECT_EQ(TestGeneration::Old, pointer(root)->generation);
        }
    }

    TEST(GCTracingCollector, MixedGenerationGraphsMatchOracleInBothModes)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap(3);
            TestObject *head = heap.make_object();
            TestObject *old = heap.make_object();
            TestObject *young = heap.make_object();
            TestObject *dead_old = heap.make_object();
            old->generation = TestGeneration::Old;
            dead_old->generation = TestGeneration::Old;
            head->strong_cells = {TestCell::reference(old),
                                  TestCell::reference(young)};
            young->strong_cells = {TestCell::reference(head)};
            head->weak_cells = {TestCell::reference(old),
                                TestCell::reference(dead_old)};
            // The old node has no outgoing young edges, so this fixture needs
            // no remembered slots beyond its roots in YoungOnly mode.
            std::array roots = {TestCell::reference(head)};
            expect_evacuation(heap, roots, kind);
        }
    }

    TEST(GCTracingCollector, NonMovingRootReachesMovingCycleAndWeakOnlyGarbage)
    {
        for(auto destination:
            {EvacuationDestination::Ordinary, EvacuationDestination::Stable})
        {
            TestHeap heap(1);
            TestObject *owner = heap.make_non_moving_object();
            TestObject *child = heap.make_object();
            TestObject *dead = heap.make_non_moving_object();
            child->preferred_destination = destination;
            owner->strong_cells = {TestCell::reference(child),
                                   TestCell::reference(child)};
            child->strong_cells = {TestCell::reference(owner),
                                   TestCell::reference(child)};
            owner->weak_cells = {TestCell::reference(child),
                                 TestCell::reference(dead)};
            child->weak_cells = {TestCell::reference(owner),
                                 TestCell::reference(dead)};
            std::array roots = {TestCell::reference(owner),
                                TestCell::reference(owner)};
            expect_evacuation(heap, roots, TestCollectionKind::Full);
        }
    }

    TEST(GCTracingCollector,
         FreshNonMovingCopiesAreMarkedBeforeRootsAreRewritten)
    {
        for(auto kind:
            {TestCollectionKind::YoungOnly, TestCollectionKind::Full})
        {
            TestHeap heap(1);
            TestObject *existing = heap.make_non_moving_object();
            TestObject *source = heap.make_object();
            TestObject *child = heap.make_object();
            source->preferred_destination = EvacuationDestination::Stable;
            source->strong_cells = {TestCell::reference(source),
                                    TestCell::reference(existing),
                                    TestCell::reference(child)};
            existing->strong_cells = {TestCell::reference(source)};
            child->strong_cells = {TestCell::reference(source)};
            TestHeapAdapter adapter(heap, kind);
            ScanCounts scans;
            TracingCollector collection(adapter, ScanObserver{scans});
            TestCell root = TestCell::reference(source);
            collection.add_root(TestSlot(root));
            TestObject *copy = pointer(root);
            ASSERT_NE(source, copy);
            EXPECT_EQ(kind == TestCollectionKind::Full,
                      adapter.is_selected(copy));
            EXPECT_TRUE(adapter.is_marked(copy));
            EXPECT_EQ(0u, scans[copy]);

            // A weak reference directly to the canonical copy resolves before
            // scanning, without marking or tracing another object.
            TestCell weak = TestCell::reference(copy);
            collection.add_weak_root(
                TestHeapAdapter::WeakUnit::bind<repair_test_weak_field>(weak));
            EXPECT_EQ(TestCell::reference(copy), weak);
            EXPECT_EQ(0u, scans[copy]);
            collection.add_root(TestSlot(root));
            TestCell original_root = TestCell::reference(source);
            collection.add_root(TestSlot(original_root));
            collection.finish();
            EXPECT_EQ(copy, pointer(original_root));
            EXPECT_EQ(copy, pointer(copy->strong_cells[0]));
            EXPECT_EQ(existing, pointer(copy->strong_cells[1]));
            ASSERT_NE(nullptr, adapter.forwarded_to(child));
            EXPECT_EQ(adapter.forwarded_to(child),
                      pointer(copy->strong_cells[2]));
            EXPECT_EQ(copy,
                      pointer(adapter.forwarded_to(child)->strong_cells[0]));
            EXPECT_EQ(1u, scans[copy]);
            EXPECT_EQ(kind == TestCollectionKind::Full ? 1u : 0u,
                      scans[existing]);
            EXPECT_EQ(1u, heap.destination_object_count(
                              EvacuationDestination::Stable));
            EXPECT_EQ(1u, heap.destination_object_count(
                              EvacuationDestination::Ordinary));
        }
    }

    TEST(GCTracingCollector,
         SharedNonMovingWeakUnitsUseMarksForOldAndFreshTargets)
    {
        TestHeap heap;
        TestObject *source = heap.make_object();
        source->preferred_destination = EvacuationDestination::Stable;
        TestObject *late = heap.make_non_moving_object();
        TestObject *dead = heap.make_non_moving_object();
        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        ScanCounts scans;
        TracingCollector collection(adapter, ScanObserver{scans});
        TestCell root = TestCell::reference(source);
        collection.add_root(TestSlot(root));
        TestObject *copy = pointer(root);
        TestWeakEntry retained =
            TestWeakEntry::active(copy, late, TestCell::reference(copy));
        TestWeakEntry invalidated =
            TestWeakEntry::active(copy, late, TestCell::reference(dead));
        for(TestWeakEntry *entry: {&retained, &invalidated})
        {
            collection.add_weak_root(
                TestHeapAdapter::WeakUnit::bind<repair_test_weak_entry>(
                    *entry));
            EXPECT_EQ(1u, entry->repair_count);
            EXPECT_EQ(0u, entry->reset_count);
        }
        EXPECT_FALSE(adapter.is_marked(late));
        EXPECT_FALSE(adapter.is_marked(dead));
        TestCell late_root = TestCell::reference(late);
        collection.add_root(TestSlot(late_root));
        collection.finish();
        EXPECT_EQ((std::array{copy, late}), retained.guards);
        EXPECT_EQ(TestCell::reference(copy), retained.payload);
        EXPECT_EQ(2u, retained.repair_count);
        EXPECT_EQ(0u, retained.reset_count);
        EXPECT_EQ((std::array<TestObject *, 2>{nullptr, nullptr}),
                  invalidated.guards);
        EXPECT_EQ(TestCell::immediate(0), invalidated.payload);
        EXPECT_EQ(1u, invalidated.reset_count);
        EXPECT_EQ(1u, scans[copy]);
        EXPECT_EQ(1u, scans[late]);
        EXPECT_EQ(0u, scans[dead]);
    }

    TEST(GCTracingCollector, WeakOnlyUnmarkedNonMovingAllocationIsNotKeptAlive)
    {
        TestHeap heap;
        TestObject *source = heap.make_object();
        TestObject *child = heap.make_object();
        source->preferred_destination = EvacuationDestination::Stable;
        source->strong_cells = {TestCell::reference(child)};
        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        // The raw primitive does not publish or mark its allocation. Placement
        // in destination storage alone must not grant weak liveness.
        TestObject *allocation = adapter.copy_object(source);
        TestCell weak = TestCell::reference(allocation);
        ScanCounts scans;
        TracingCollector collection(adapter, ScanObserver{scans});
        collection.add_weak_root(
            TestHeapAdapter::WeakUnit::bind<repair_test_weak_field>(weak));
        EXPECT_EQ(TestCell::reference(allocation), weak);
        EXPECT_FALSE(adapter.is_marked(allocation));
        collection.finish();
        EXPECT_EQ(TestCell::reference(nullptr), weak);
        EXPECT_FALSE(adapter.is_marked(allocation));
        EXPECT_EQ(0u, scans[allocation]);
        EXPECT_EQ(nullptr, adapter.forwarded_to(child));
    }

    TEST(GCTracingCollector, NonMovingOnlyCyclesNeedNoCopies)
    {
        TestHeap heap;
        TestObject *first = heap.make_non_moving_object();
        TestObject *second = heap.make_non_moving_object();
        TestObject *dead = heap.make_object();
        first->strong_cells = {TestCell::reference(second),
                               TestCell::reference(first)};
        second->strong_cells = {TestCell::reference(first)};
        second->weak_cells = {TestCell::reference(dead),
                              TestCell::reference(first)};
        std::array roots = {TestCell::reference(first)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
        EXPECT_EQ(
            0u, heap.destination_object_count(EvacuationDestination::Ordinary));
        EXPECT_EQ(0u,
                  heap.destination_object_count(EvacuationDestination::Stable));
    }

    TEST(GCTracingCollector,
         WeakOnlyNonMovingOwnerDoesNotRetainItsStrongChildren)
    {
        TestHeap heap;
        TestObject *head = heap.make_object();
        TestObject *dead_owner = heap.make_non_moving_object();
        TestObject *dead_child = heap.make_object();
        dead_owner->strong_cells = {TestCell::reference(dead_child),
                                    TestCell::reference(dead_owner)};
        head->weak_cells = {TestCell::reference(dead_owner),
                            TestCell::reference(dead_child)};
        std::array roots = {TestCell::reference(head)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
    }

    TEST(GCTracingCollector,
         NonMovingOwnerKeepsRepairedSlotsAfterSourceDisposal)
    {
        TestHeap heap(1);
        TestObject *owner = heap.make_non_moving_object();
        TestObject *child = heap.make_object();
        owner->strong_cells = {TestCell::reference(child)};
        child->strong_cells = {TestCell::reference(owner)};
        owner->weak_cells = {TestCell::reference(child)};
        TestHeapAdapter adapter(heap, TestCollectionKind::Full);
        ScanCounts scans;
        TracingCollector collection(adapter, ScanObserver{scans});
        TestCell root = TestCell::reference(owner);
        collection.add_root(TestSlot(root));
        collection.finish();
        TestObject *copy = adapter.forwarded_to(child);
        ASSERT_NE(nullptr, copy);
        heap.discard_source_storage(TestCollectionKind::Full);
        ASSERT_EQ(1u, heap.objects().size());
        EXPECT_EQ(owner, pointer(root));
        EXPECT_EQ(copy, pointer(owner->strong_cells[0]));
        EXPECT_EQ(owner, pointer(copy->strong_cells[0]));
        EXPECT_EQ(TestCell::reference(copy), owner->weak_cells[0]);
        EXPECT_EQ(1u, scans[owner]);
    }

    TEST(GCTracingCollector, EmptyNullAndImmediateRoots)
    {
        TestHeap heap;
        expect_evacuation(heap, {}, TestCollectionKind::Full);
        heap.make_object();
        std::array roots = {TestCell::reference(nullptr),
                            TestCell::immediate(42)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
    }

    TEST(GCTracingCollector, CyclesSharingDuplicateRootsAndWeakOnlyGarbage)
    {
        TestHeap heap(1);
        TestObject *a = heap.make_object();
        TestObject *b = heap.make_object();
        TestObject *c = heap.make_object();
        TestObject *weak = heap.make_object();
        a->strong_cells = {TestCell::reference(a), TestCell::reference(b),
                           TestCell::reference(c)};
        b->strong_cells = {TestCell::reference(c), TestCell::reference(a)};
        c->strong_cells = {TestCell::immediate(-7),
                           TestCell::reference(nullptr)};
        a->weak_cells = {TestCell::reference(weak), TestCell::reference(c)};
        std::array roots = {TestCell::reference(a), TestCell::reference(a),
                            TestCell::reference(c)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
    }

    TEST(GCTracingCollector, OrdinaryAndStablePathsJoinSameClosure)
    {
        TestHeap heap(1);
        TestObject *first = heap.make_object();
        TestObject *first_backing = heap.make_object();
        TestObject *second = heap.make_object();
        TestObject *second_backing = heap.make_object();
        TestObject *child = heap.make_object();
        first->strong_cells = {TestCell::reference(first_backing)};
        first_backing->preferred_destination = EvacuationDestination::Stable;
        first_backing->strong_cells = {TestCell::reference(second)};
        second->strong_cells = {TestCell::reference(second_backing)};
        second_backing->strong_cells = {TestCell::reference(first),
                                        TestCell::reference(child)};
        child->preferred_destination = EvacuationDestination::Stable;
        child->strong_cells = {TestCell::reference(child)};
        std::array roots = {TestCell::reference(first)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
        EXPECT_EQ(2u,
                  heap.destination_object_count(EvacuationDestination::Stable));
        EXPECT_EQ(
            3u, heap.destination_object_count(EvacuationDestination::Ordinary));
    }

    TEST(GCTracingCollector, MinorNonMovingRootsNeedExplicitRememberedSlots)
    {
        TestHeap heap(1);
        TestHeapAdapter adapter(heap, TestCollectionKind::YoungOnly);
        TestObject *child = heap.make_object();
        TestObject *source = heap.make_object();
        source->preferred_destination = EvacuationDestination::Stable;
        TestObject *old = adapter.copy_object(source);
        old->strong_cells = {TestCell::reference(child)};
        TestCell root = TestCell::reference(old);
        ScanCounts scans;
        TracingCollector collection(adapter, ScanObserver{scans});
        collection.add_root(TestSlot(root));
        collection.drain();
        EXPECT_EQ(old, pointer(root));
        EXPECT_EQ(0u, scans[old]);
        EXPECT_EQ(nullptr, adapter.forwarded_to(child));
        collection.add_root(TestSlot(old->strong_cells[0]));
        collection.drain();
        EXPECT_EQ(adapter.forwarded_to(child), pointer(old->strong_cells[0]));
        ASSERT_NE(nullptr, adapter.forwarded_to(child));
        EXPECT_EQ(1u, scans[adapter.forwarded_to(child)]);
    }

    TEST(GCTracingCollector, WideFrontierAndChunkGrowthDuringScanning)
    {
        TestHeap heap(7);
        TestObject *root = heap.make_object();
        for(size_t idx = 0; idx < 4096; ++idx)
        {
            TestObject *child = heap.make_object();
            child->preferred_destination =
                idx % 2 == 0 ? EvacuationDestination::Stable
                             : EvacuationDestination::Ordinary;
            child->strong_cells = {TestCell::reference(root)};
            root->strong_cells.push_back(TestCell::reference(child));
        }
        std::array roots = {TestCell::reference(root)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
    }

    TEST(GCTracingCollector, DeepChainUsesWorklistRatherThanRecursiveTraversal)
    {
        TestHeap heap(127);
        TestObject *head = heap.make_object();
        TestObject *tail = head;
        for(size_t idx = 0; idx < 30000; ++idx)
        {
            TestObject *next = heap.make_object();
            tail->strong_cells = {TestCell::reference(next)};
            tail = next;
        }
        std::array roots = {TestCell::reference(head)};
        expect_evacuation(heap, roots, TestCollectionKind::Full);
    }

    TEST(GCTracingCollector, SeededGraphsMatchIndependentOracle)
    {
        std::mt19937 random(0x5eed);
        for(size_t trial = 0; trial < 24; ++trial)
        {
            SCOPED_TRACE(trial);
            TestHeap heap(3);
            std::vector<TestObject *> objects;
            for(size_t idx = 0; idx < 96; ++idx)
            {
                TestObject *object = idx % 4 == 0
                                         ? heap.make_non_moving_object()
                                         : heap.make_object();
                if(idx % 4 == 1)
                {
                    object->generation = TestGeneration::Old;
                }
                objects.push_back(object);
            }
            for(TestObject *object: objects)
            {
                object->preferred_destination =
                    random() % 3 == 0 ? EvacuationDestination::Stable
                                      : EvacuationDestination::Ordinary;
                for(size_t edge = 0; edge < 3; ++edge)
                {
                    object->strong_cells.push_back(TestCell::reference(
                        objects[random() % objects.size()]));
                }
                object->strong_cells.push_back(TestCell::immediate(random()));
                object->weak_cells = {
                    TestCell::reference(objects[random() % objects.size()]),
                    TestCell::immediate(0), TestCell::immediate(-7),
                    TestCell::reference(nullptr)};
            }
            std::array roots = {
                TestCell::reference(objects[random() % objects.size()])};
            expect_evacuation(heap, roots, TestCollectionKind::Full);
        }
    }

    TEST(GCTracingCollector, NullCopyIsFatalBeforePublishingForwarding)
    {
        TestHeap heap;
        TestCell root = TestCell::reference(heap.make_object());
        NullCopyAdapter failing_copy(heap, TestCollectionKind::Full);
        TracingCollector<NullCopyAdapter> copying(failing_copy);
        EXPECT_DEATH(copying.add_root(TestSlot(root)),
                     "test GC allocation failed");
    }

    TEST(GCTracingCollector, DestinationExhaustionDuringScanningIsFatal)
    {
        for(auto destination:
            {EvacuationDestination::Ordinary, EvacuationDestination::Stable})
        {
            TestHeap heap(1);
            TestHeapAdapter adapter(heap, TestCollectionKind::Full);
            TestObject *source = heap.make_object();
            TestObject *child = heap.make_object();
            child->preferred_destination = destination;
            source->strong_cells = {TestCell::reference(child)};
            TestCell root = TestCell::reference(source);
            TracingCollector<TestHeapAdapter> collection(adapter);
            collection.add_root(TestSlot(root));
            ASSERT_NE(nullptr, adapter.forwarded_to(source));
            heap.limit_destination_chunks(
                destination, heap.destination_chunk_count(destination));
            EXPECT_DEATH(collection.drain(), "test GC allocation failed");
        }
    }
}  // namespace cl::gc::test
