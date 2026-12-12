#include "gc/clover_heap_adapter.h"
#include "gc/evacuation.h"
#include "gc/evacuation_destinations.h"
#include "gc/evacuation_spaces.h"
#include "gc/remembered_set.h"
#include "gc/stable_spaces.h"
#include "gc_stable_destination.h"
#include "memory/bump_heap.h"
#include "memory/heap_constants.h"
#include "memory/slab_pool.h"
#include "object_model/overflow_slots.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_map.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    using namespace cl;
    using namespace cl::gc;

    enum class CollectionKind
    {
        Young,
        Full
    };
    enum class Destination
    {
        Old,
        NonMoving
    };

    // These objects never enter the RC heap or ZCT. Initialize fixture edges
    // without retaining stores, and discard raw slabs without releasing cells
    // or invoking destructors (including after destructive forwarding).
    OverflowSlots *make_slots(auto &space, uint32_t capacity,
                              HeapGenerationState generation)
    {
        auto *object = std::construct_at(
            reinterpret_cast<OverflowSlots *>(
                space.allocate(OverflowSlots::allocation_size_for(capacity))),
            0u, capacity);
        object->set_generation_state(generation);
        return object;
    }

    void connect(OverflowSlots *owner, size_t index, HeapObject *target)
    {
        static_assert(sizeof(Value) == sizeof(target));
        ASSERT_LT(index, owner->get_capacity());
        std::memcpy(owner->slot_value_base() + index, &target, sizeof(target));
    }

    HeapObject *edge(OverflowSlots *owner, size_t index)
    {
        return HeapReferenceSlot(owner->slot_value_base() + index)
            .load_pointer();
    }

    std::vector<std::byte> snapshot_payload(OverflowSlots *object)
    {
        size_t size =
            OverflowSlots::copy_size_in_bytes(object) - sizeof(HeapObject);
        std::vector<std::byte> bytes(size);
        std::memcpy(bytes.data(),
                    reinterpret_cast<std::byte *>(object) + sizeof(HeapObject),
                    size);
        return bytes;
    }

    void expect_unchanged_payload(HeapObject *source,
                                  std::span<const std::byte> before)
    {
        // Never ask a forwarded source for layout/aux/RC metadata.
        EXPECT_EQ(0, std::memcmp(before.data(),
                                 reinterpret_cast<std::byte *>(source) +
                                     sizeof(HeapObject),
                                 before.size()));
    }

    struct WeakRoot
    {
        HeapObject *target;
        size_t repairs = 0;

        static WeakRepairResult repair(WeakRoot &root,
                                       cl::WeakResolver resolver)
        {
            ++root.repairs;
            if(root.target == nullptr)
            {
                return WeakRepairResult::Complete;
            }
            auto result = resolver(root.target);
            switch(result.state)
            {
                case WeakState::Resolved:
                    root.target = result.target;
                    return WeakRepairResult::Complete;
                case WeakState::Pending:
                    return WeakRepairResult::Pending;
                case WeakState::Dead:
                    root.target = nullptr;
                    return WeakRepairResult::Complete;
            }
            cl::fatal("invalid weak resolution in test");
        }

        cl::WeakRepairUnit unit()
        {
            return cl::WeakRepairUnit::bind<repair>(*this);
        }
    };

    template <CollectionKind Kind, typename Placement>
    class RealLayoutTestAdapter
    {
    public:
        using Object = HeapObject;
        using Slot = HeapReferenceSlot;
        using WeakUnit = cl::WeakRepairUnit;

        RealLayoutTestAdapter(const EvacuationSpaces &inputs,
                              EvacuationDestinations &destinations,
                              Placement placement)
            : inputs_(inputs), destinations_(destinations),
              placement_(std::move(placement))
        {
        }

        bool is_collected(Object *object) const
        {
            return selected_slab(object) != nullptr || inputs_.contains(object);
        }

        bool is_movable(Object *object) const
        {
            return !object->is_non_moving();
        }

        Object *forwarded_to(Object *object) const
        {
            return object->is_forwarded() ? object->forwarding_target()
                                          : nullptr;
        }

        Object *copy_object(Object *source)
        {
            Object *copy;
            switch(placement_(source))
            {
                case Destination::Old:
                    copy = destinations_.copy_to_old(source);
                    break;
                case Destination::NonMoving:
                    copy = destinations_.copy_to_non_moving(source);
                    break;
                default:
                    fatal("invalid placement in real-layout test");
            }
            copies_.push_back(copy);
            return copy;
        }

        void install_forwarding(Object *source, Object *destination)
        {
            source->install_forwarding_target(destination);
        }

        bool try_mark(Object *object)
        {
            if(auto *slab = selected_slab(object))
            {
                return slab->stable_try_mark(
                    reinterpret_cast<const char *>(object));
            }
            // Copies on fresh slabs still need exactly one scan.
            return tracing_.try_mark(object);
        }

        bool is_marked(Object *object) const
        {
            if(auto *slab = selected_slab(object))
            {
                return slab->stable_is_marked(
                    reinterpret_cast<const char *>(object));
            }
            return tracing_.is_marked(object);
        }

        template <typename Visitor>
        void visit_strong_slots(Object *object, Visitor &&visitor)
        {
            ASSERT_FALSE(object->is_forwarded());
            ++scans_[object];
            tracing_.visit_strong_slots(object, std::forward<Visitor>(visitor));
        }

        template <typename Visitor>
        void visit_weak_units(Object *object, Visitor &&visitor)
        {
            ASSERT_FALSE(object->is_forwarded());
            tracing_.visit_weak_units(object, std::forward<Visitor>(visitor));
        }

        [[noreturn]] void allocation_failure() const
        {
            fatal("real-layout evacuation test allocation failed");
        }

        size_t scan_count(Object *object) const
        {
            auto found = scans_.find(object);
            return found == scans_.end() ? 0 : found->second;
        }

        std::span<Object *const> copies() const { return copies_; }

        void expect_canonical_copies() const
        {
            for(Object *copy: copies_)
            {
                EXPECT_FALSE(copy->is_forwarded());
                EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
                EXPECT_EQ(0, copy->refcount());
                EXPECT_EQ(1u, scan_count(copy));
                EXPECT_TRUE(is_marked(copy));
                EXPECT_FALSE(inputs_.contains(copy));
                visit_strong_reference_slots(copy, [&](Slot slot) {
                    if(Object *target = slot.load_pointer())
                    {
                        EXPECT_FALSE(inputs_.contains(target));
                    }
                });
            }
        }

    private:
        static SlabAllocator *selected_slab(Object *object)
        {
            if constexpr(Kind == CollectionKind::Full)
            {
                if(object->is_non_moving())
                {
                    auto *slab = SlabAllocator::from_object(object);
                    if(slab->is_participating_in_collection())
                    {
                        return slab;
                    }
                }
            }
            return nullptr;
        }

        CloverHeapAdapter tracing_;
        const EvacuationSpaces &inputs_;
        EvacuationDestinations &destinations_;
        Placement placement_;
        absl::flat_hash_map<Object *, size_t> scans_;
        std::vector<Object *> copies_;
    };

    TEST(GCRealLayoutEvacuation, MinorUsesRememberedSlotsAndRetainsDestinations)
    {
        SlabPool pool;
        BumpHeap old(pool, value_refcounted_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        auto *old_owner = make_slots(old, 1, HeapGenerationState::Old);
        auto *fixed_owner = make_slots(non_moving, 1, HeapGenerationState::Old);
        fixed_owner->make_non_moving();
        HeapObject *root = old_owner;
        HeapObject *fixed_root = fixed_owner;
        RememberedSet remembered;
        WeakRoot dead{nullptr};
        {
            BumpHeap nursery(pool, value_refcounted_ptr_tag);
            auto *first = make_slots(nursery, 3, HeapGenerationState::Young);
            auto *second = make_slots(nursery, 1, HeapGenerationState::Young);
            dead.target = make_slots(nursery, 0, HeapGenerationState::Young);
            connect(first, 0, second);
            connect(first, 1, second);
            first->slot_value_base()[2] = Value::from_smi(73);
            connect(second, 0, first);
            connect(old_owner, 0, first);
            remembered.record_store(old_owner, first);
            connect(fixed_owner, 0, second);
            remembered.record_store(fixed_owner, second);
            auto first_before = snapshot_payload(first);
            auto second_before = snapshot_payload(second);
            std::array spaces{
                EvacuationSpace{&nursery, HeapGenerationState::Young}};
            EvacuationSpaces inputs(spaces);
            EvacuationDestinations destinations(old, non_moving);
            auto placement = [second](HeapObject *object) {
                return object == second ? Destination::NonMoving
                                        : Destination::Old;
            };
            RealLayoutTestAdapter<CollectionKind::Young, decltype(placement)>
                adapter(inputs, destinations, placement);
            Evacuation collection(adapter);
            collection.add_weak_root(dead.unit());
            collection.add_root(HeapReferenceSlot(&root));
            collection.add_root(HeapReferenceSlot(&fixed_root));
            collection.drain();
            EXPECT_TRUE(adapter.copies().empty());
            remembered.for_each_owner([&](HeapObject *owner) {
                collection.add_remembered_owner(owner);
            });
            collection.finish();
            remembered.clear_after_collection();
            ASSERT_EQ(2u, adapter.copies().size());
            adapter.expect_canonical_copies();
            EXPECT_EQ(1u, adapter.scan_count(old_owner));
            EXPECT_EQ(1u, adapter.scan_count(fixed_owner));
            ASSERT_TRUE(first->is_forwarded());
            ASSERT_TRUE(second->is_forwarded());
            EXPECT_EQ(first->forwarding_target(), edge(old_owner, 0));
            EXPECT_EQ(second->forwarding_target(), edge(fixed_owner, 0));
            EXPECT_TRUE(inputs.contains(first));
            EXPECT_TRUE(inputs.contains(second));
            expect_unchanged_payload(first, first_before);
            expect_unchanged_payload(second, second_before);
            EXPECT_EQ(nullptr, dead.target);
            EXPECT_EQ(2u, dead.repairs);
        }
        EXPECT_EQ(old_owner, root);
        EXPECT_EQ(fixed_owner, fixed_root);
        auto *first = static_cast<OverflowSlots *>(edge(old_owner, 0));
        auto *second = static_cast<OverflowSlots *>(edge(fixed_owner, 0));
        EXPECT_FALSE(first->is_non_moving());
        EXPECT_TRUE(second->is_non_moving());
        EXPECT_EQ(second, edge(first, 0));
        EXPECT_EQ(second, edge(first, 1));
        EXPECT_EQ(first, edge(second, 0));
        EXPECT_EQ(Value::from_smi(73), first->get(2));
    }

    TEST(GCRealLayoutEvacuation, SuccessiveMinorsConsumeHandedOffOwners)
    {
        SlabPool pool;
        BumpHeap old(pool, value_refcounted_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        auto *owner = make_slots(old, 2, HeapGenerationState::Old);
        auto *fixed = make_slots(non_moving, 1, HeapGenerationState::Old);
        auto *overwritten = make_slots(old, 1, HeapGenerationState::Old);
        fixed->make_non_moving();
        std::array owners{owner, fixed, overwritten};
        RememberedSet remembered;
        for(size_t iteration = 0; iteration < 2; ++iteration)
        {
            {
                BumpHeap nursery(pool, value_refcounted_ptr_tag);
                auto *dead = make_slots(nursery, 0, HeapGenerationState::Young);
                auto *live = make_slots(nursery, 1, HeapGenerationState::Young);
                connect(live, 0, live);
                {
                    RememberedSet retiring;
                    connect(owner, 0, dead);
                    retiring.record_store(owner, dead);
                    owner->slot_value_base()[0] = Value::None();
                    retiring.record_store(owner, nullptr);
                    connect(owner, 1, live);
                    retiring.record_store(owner, live);
                    connect(fixed, 0, live);
                    remembered.record_store(fixed, live);
                    connect(overwritten, 0, dead);
                    retiring.record_store(overwritten, dead);
                    overwritten->slot_value_base()[0] = Value::None();
                    retiring.record_store(overwritten, nullptr);
                    remembered.adopt_from(std::move(retiring));
                    EXPECT_TRUE(retiring.empty());
                }
                // The source buffer is destroyed before collection. Owner
                // membership must persist in the receiving buffer.

                // Independent exhaustive scan of the declared old fixtures:
                // recording may conservatively retain overwritten owners, but
                // must cover every owner that still has a young strong edge.
                std::unordered_set<HeapObject *> expected;
                for(OverflowSlots *object: owners)
                {
                    visit_strong_reference_slots(
                        object, [&](HeapReferenceSlot slot) {
                            if(HeapObject *target = slot.load_pointer();
                               target != nullptr &&
                               target->generation_state() ==
                                   HeapGenerationState::Young)
                            {
                                expected.insert(object);
                            }
                        });
                }
                std::unordered_set<HeapObject *> recorded;
                remembered.for_each_owner([&](HeapObject *object) {
                    EXPECT_TRUE(recorded.insert(object).second);
                });
                EXPECT_EQ(2u, expected.size());
                EXPECT_EQ(3u, recorded.size());
                for(HeapObject *object: expected)
                {
                    EXPECT_TRUE(recorded.contains(object));
                }

                std::array spaces{
                    EvacuationSpace{&nursery, HeapGenerationState::Young}};
                EvacuationSpaces inputs(spaces);
                EvacuationDestinations destinations(old, non_moving);
                auto placement = [](HeapObject *) { return Destination::Old; };
                RealLayoutTestAdapter<CollectionKind::Young,
                                      decltype(placement)>
                    adapter(inputs, destinations, placement);
                Evacuation collection(adapter);
                WeakRoot weak_dead{dead};
                collection.add_weak_root(weak_dead.unit());
                remembered.for_each_owner([&](HeapObject *object) {
                    collection.add_remembered_owner(object);
                });
                collection.finish();
                remembered.clear_after_collection();
                EXPECT_EQ(1u, adapter.copies().size());
                adapter.expect_canonical_copies();
                EXPECT_FALSE(dead->is_forwarded());
                EXPECT_EQ(nullptr, weak_dead.target);
                EXPECT_EQ(edge(owner, 1), edge(fixed, 0));
            }
            EXPECT_TRUE(remembered.empty());
            for(OverflowSlots *object: owners)
            {
                EXPECT_EQ(HeapGenerationState::Old, object->generation_state());
                EXPECT_EQ(0, object->refcount());
            }
            EXPECT_TRUE(fixed->is_non_moving());
            auto *survivor = static_cast<OverflowSlots *>(edge(owner, 1));
            EXPECT_EQ(survivor, edge(survivor, 0));
            EXPECT_EQ(Value::None(), overwritten->get(0));
        }
    }

    TEST(GCRealLayoutEvacuation, FullPreservesStableCopyThroughSweep)
    {
        SlabPool pool;
        StableHeap stable(pool);
        auto cleanup = test::retire_stable_on_exit(stable);
        BumpHeap next_old(pool, value_refcounted_ptr_tag);
        BumpHeap nursery(pool, value_refcounted_ptr_tag);
        auto *dead = make_slots(stable, 1, HeapGenerationState::Old);
        auto *owner = make_slots(stable, 1, HeapGenerationState::Old);
        dead->make_non_moving();
        owner->make_non_moving();
        auto *young = make_slots(nursery, 1, HeapGenerationState::Young);
        connect(owner, 0, young);
        connect(young, 0, young);
        HeapObject *root = owner;
        WeakRoot weak{dead};

        auto *slab = SlabAllocator::from_object(dead);
        ASSERT_EQ(slab, SlabAllocator::from_object(owner));
        char *dead_slot = reinterpret_cast<char *>(dead);
        ASSERT_EQ(0u, slab->stable_slot_index(dead_slot));
        ASSERT_EQ(1u, slab->stable_slot_index(reinterpret_cast<char *>(owner)));

        std::array spaces{
            EvacuationSpace{&nursery, HeapGenerationState::Young}};
        EvacuationSpaces inputs(spaces);
        EvacuationDestinations destinations(next_old, stable);
        auto placement = [](HeapObject *) { return Destination::NonMoving; };
        std::array heaps{&stable};
        StableSpaces selected(heaps);
        const auto &free_slots = slab->stable_scratch_bitmap();
        RealLayoutTestAdapter<CollectionKind::Full, decltype(placement)>
            adapter(inputs, destinations, placement);
        Evacuation collection(adapter);
        collection.add_weak_root(weak.unit());
        collection.add_root(HeapReferenceSlot(&root));
        EXPECT_TRUE(adapter.is_marked(owner));
        EXPECT_TRUE(free_slots.test(2));
        collection.drain();

        ASSERT_EQ(1u, adapter.copies().size());
        ASSERT_TRUE(young->is_forwarded());
        auto *copy = static_cast<OverflowSlots *>(young->forwarding_target());
        ASSERT_EQ(adapter.copies().front(), copy);
        ASSERT_TRUE(copy->is_non_moving());
        ASSERT_EQ(2u, slab->stable_slot_index(reinterpret_cast<char *>(copy)));
        EXPECT_EQ(owner, root);
        EXPECT_EQ(copy, edge(owner, 0));
        EXPECT_EQ(copy, edge(copy, 0));
        EXPECT_EQ(1u, adapter.scan_count(owner));
        adapter.expect_canonical_copies();
        EXPECT_EQ(0u, adapter.scan_count(dead));
        EXPECT_TRUE(free_slots.test(0));
        EXPECT_FALSE(free_slots.test(1));
        EXPECT_FALSE(free_slots.test(2));

        // The weak target is still pending. Only the installed bitmap can
        // supply storage, so neither the victim nor the new copy is reusable.
        ASSERT_EQ(dead, weak.target);
        EXPECT_EQ(1u, weak.repairs);
        const size_t extent = OverflowSlots::allocation_size_for(1);
        char *probe = stable.allocate(extent);
        ASSERT_EQ(3u, slab->stable_slot_index(probe));
        EXPECT_TRUE(free_slots.test(3));

        collection.finish();
        ASSERT_EQ(nullptr, weak.target);
        EXPECT_EQ(2u, weak.repairs);
        // Retire the raw victim and unused probe together. No RC teardown.
        std::vector<char *> retired;
        selected.sweep([&](char *slot) {
            EXPECT_EQ(nullptr, weak.target);
            EXPECT_TRUE(slab->is_participating_in_collection());
            retired.push_back(slot);
        });
        EXPECT_EQ((std::vector<char *>{dead_slot, probe}), retired);
        EXPECT_FALSE(slab->is_participating_in_collection());
        EXPECT_EQ(dead_slot, stable.allocate(extent));
        EXPECT_EQ(probe, stable.allocate(extent));
        EXPECT_EQ(copy, edge(owner, 0));
        EXPECT_EQ(copy, edge(copy, 0));
    }

    TEST(GCRealLayoutEvacuation,
         FullSweepsExistingAndFreshSlabsAcrossCollections)
    {
        SlabPool pool;
        StableHeap stable(pool);
        auto cleanup = test::retire_stable_on_exit(stable);
        std::array heaps{&stable};
        BumpHeap old(pool, value_refcounted_ptr_tag);
        EvacuationDestinations destinations(old, stable);
        auto placement = [](HeapObject *) { return Destination::NonMoving; };
        using Adapter =
            RealLayoutTestAdapter<CollectionKind::Full, decltype(placement)>;

        // Three 16 KiB slots fit. The first copy fills the last hole.
        constexpr uint32_t capacity = 1500;
        auto *owner = make_slots(stable, capacity, HeapGenerationState::Old);
        auto *dead = make_slots(stable, capacity, HeapGenerationState::Old);
        owner->make_non_moving();
        dead->make_non_moving();
        auto *original = SlabAllocator::from_object(owner);
        ASSERT_EQ(original, SlabAllocator::from_object(dead));
        WeakRoot victim{dead};
        WeakRoot weak{nullptr};
        HeapObject *root = owner;
        {
            BumpHeap nursery(pool, value_refcounted_ptr_tag);
            auto *a = make_slots(nursery, capacity, HeapGenerationState::Young);
            auto *b = make_slots(nursery, capacity, HeapGenerationState::Young);
            auto *large = make_slots(nursery, 9000, HeapGenerationState::Young);
            connect(owner, 0, a);
            connect(a, 0, b);
            connect(a, 1, b);
            connect(b, 0, large);
            connect(large, 0, a);

            std::array sources{
                EvacuationSpace{&nursery, HeapGenerationState::Young}};
            EvacuationSpaces inputs(sources);
            StableSpaces selected(heaps);
            Adapter adapter(inputs, destinations, placement);
            Evacuation collection(adapter);
            weak.target = large;
            collection.add_weak_root(weak.unit());
            collection.add_weak_root(victim.unit());
            collection.add_root(HeapReferenceSlot(&root));
            collection.finish();
            ASSERT_EQ(3u, adapter.copies().size());
            adapter.expect_canonical_copies();
            EXPECT_EQ(original,
                      SlabAllocator::from_object(a->forwarding_target()));
            EXPECT_TRUE(adapter.is_collected(a->forwarding_target()));
            EXPECT_FALSE(adapter.is_collected(b->forwarding_target()));
            EXPECT_FALSE(adapter.is_collected(large->forwarding_target()));
            size_t retired = 0;
            selected.sweep([&](char *slot) {
                EXPECT_EQ(nullptr, victim.target);
                EXPECT_EQ(reinterpret_cast<char *>(dead), slot);
                ++retired;
            });
            EXPECT_EQ(1u, retired);
        }

        auto *first = static_cast<OverflowSlots *>(edge(owner, 0));
        auto *second = static_cast<OverflowSlots *>(edge(first, 0));
        auto *oversized = static_cast<OverflowSlots *>(edge(second, 0));
        ASSERT_EQ(oversized, weak.target);
        EXPECT_EQ(second, edge(first, 1));
        EXPECT_EQ(first, edge(oversized, 0));
        // The fresh slab keeps both its copy and its allocation cursor.
        auto *extra = make_slots(stable, capacity, HeapGenerationState::Old);
        extra->make_non_moving();
        EXPECT_EQ(reinterpret_cast<char *>(second) + 16 * 1024,
                  reinterpret_cast<char *>(extra));
        EXPECT_EQ(oversized, edge(second, 0));

        // With no roots the whole cycle dies, including both fresh slabs.
        EvacuationSpaces empty({});
        StableSpaces next(heaps);
        Adapter adapter(empty, destinations, placement);
        Evacuation collection(adapter);
        collection.add_weak_root(weak.unit());
        collection.finish();
        std::unordered_set<HeapObject *> remaining{owner, first, second,
                                                   oversized, extra};
        next.sweep([&](char *slot) {
            EXPECT_EQ(nullptr, weak.target);
            EXPECT_EQ(1u,
                      remaining.erase(reinterpret_cast<HeapObject *>(slot)));
        });
        EXPECT_TRUE(remaining.empty());
        stable.visit_slabs([](const SlabAllocator &) {
            ADD_FAILURE() << "retained empty slab";
        });
    }

    TEST(GCRealLayoutEvacuation, FullRepairsMixedCyclesAndRealWeakRoots)
    {
        SlabPool pool;
        BumpHeap next_old(pool, value_refcounted_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        auto *owner = make_slots(non_moving, 1, HeapGenerationState::Old);
        auto *dead_fixed = make_slots(non_moving, 0, HeapGenerationState::Old);
        owner->make_non_moving();
        dead_fixed->make_non_moving();
        HeapObject *root = owner;
        WeakRoot live{nullptr};
        WeakRoot dead{nullptr};
        WeakRoot fixed{dead_fixed};
        WeakRoot fresh{nullptr};
        {
            BumpHeap nursery(pool, value_refcounted_ptr_tag);
            BumpHeap previous_old(pool, value_refcounted_ptr_tag);
            auto *first = make_slots(nursery, 2, HeapGenerationState::Young);
            auto *second =
                make_slots(previous_old, 1, HeapGenerationState::Old);
            auto *third =
                make_slots(previous_old, 1, HeapGenerationState::OldRemembered);
            dead.target = make_slots(previous_old, 0, HeapGenerationState::Old);
            live.target = second;
            connect(owner, 0, first);
            connect(first, 0, second);
            connect(first, 1, third);
            connect(second, 0, first);
            connect(third, 0, second);
            auto first_before = snapshot_payload(first);
            auto second_before = snapshot_payload(second);
            auto third_before = snapshot_payload(third);
            std::array spaces{
                EvacuationSpace{&nursery, HeapGenerationState::Young},
                EvacuationSpace{&previous_old, HeapGenerationState::Old}};
            EvacuationSpaces inputs(spaces);
            std::array heaps{&non_moving};
            StableSpaces selected(heaps);
            EvacuationDestinations destinations(next_old, non_moving);
            auto placement = [second](HeapObject *object) {
                return object == second ? Destination::NonMoving
                                        : Destination::Old;
            };
            RealLayoutTestAdapter<CollectionKind::Full, decltype(placement)>
                adapter(inputs, destinations, placement);
            Evacuation collection(adapter);
            for(WeakRoot *weak: {&live, &dead, &fixed})
            {
                collection.add_weak_root(weak->unit());
            }
            collection.add_root(HeapReferenceSlot(&root));
            collection.add_root(HeapReferenceSlot(&root));
            collection.drain();
            ASSERT_TRUE(first->is_forwarded());
            ASSERT_TRUE(second->is_forwarded());
            ASSERT_TRUE(third->is_forwarded());
            fresh.target = second->forwarding_target();
            collection.add_weak_root(fresh.unit());
            HeapObject *duplicate = first;
            collection.add_root(HeapReferenceSlot(&duplicate));
            collection.finish();
            ASSERT_EQ(3u, adapter.copies().size());
            adapter.expect_canonical_copies();
            EXPECT_EQ(1u, adapter.scan_count(owner));
            EXPECT_EQ(0u, adapter.scan_count(dead_fixed));
            EXPECT_FALSE(adapter.is_marked(dead_fixed));
            EXPECT_EQ(1u, fresh.repairs);
            EXPECT_EQ(fresh.target, live.target);
            EXPECT_EQ(nullptr, dead.target);
            EXPECT_EQ(nullptr, fixed.target);
            EXPECT_EQ(first->forwarding_target(), duplicate);
            ASSERT_EQ(first->forwarding_target(), edge(owner, 0));
            expect_unchanged_payload(first, first_before);
            expect_unchanged_payload(second, second_before);
            expect_unchanged_payload(third, third_before);
            size_t retired = 0;
            selected.sweep([&](char *slot) {
                EXPECT_EQ(reinterpret_cast<char *>(dead_fixed), slot);
                ++retired;
            });
            EXPECT_EQ(1u, retired);
        }
        EXPECT_EQ(owner, root);
        auto *first = static_cast<OverflowSlots *>(edge(owner, 0));
        auto *second = static_cast<OverflowSlots *>(edge(first, 0));
        auto *third = static_cast<OverflowSlots *>(edge(first, 1));
        EXPECT_EQ(second, live.target);
        EXPECT_EQ(first, edge(second, 0));
        EXPECT_EQ(second, edge(third, 0));
        EXPECT_TRUE(second->is_non_moving());
        EXPECT_FALSE(first->is_non_moving());
        EXPECT_FALSE(third->is_non_moving());
    }

    TEST(GCRealLayoutEvacuation,
         CapacityTailEdgesSurviveGrowthAndSourceDisposal)
    {
        constexpr uint32_t capacity = DefaultSlabSize / sizeof(Value) + 1;
        SlabPool pool;
        BumpHeap old(pool, value_refcounted_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        HeapObject *root;
        {
            BumpHeap nursery(pool, value_refcounted_ptr_tag);
            std::array<OverflowSlots *, 4> objects;
            for(auto &object: objects)
            {
                object =
                    make_slots(nursery, capacity, HeapGenerationState::Young);
                EXPECT_EQ(0u, object->get_size());
            }
            auto *empty = make_slots(nursery, 0, HeapGenerationState::Young);
            for(size_t index = 0; index < objects.size(); ++index)
            {
                connect(objects[index], capacity - 1,
                        objects[(index + 1) % objects.size()]);
            }
            connect(objects[0], 0, empty);
            root = objects[0];
            std::array spaces{
                EvacuationSpace{&nursery, HeapGenerationState::Young}};
            EvacuationSpaces inputs(spaces);
            EvacuationDestinations destinations(old, non_moving);
            auto placement = [&](HeapObject *object) {
                return object == objects[1] || object == objects[3]
                           ? Destination::NonMoving
                           : Destination::Old;
            };
            RealLayoutTestAdapter<CollectionKind::Young, decltype(placement)>
                adapter(inputs, destinations, placement);
            Evacuation collection(adapter);
            collection.add_root(HeapReferenceSlot(&root));
            collection.finish();
            ASSERT_EQ(5u, adapter.copies().size());
            adapter.expect_canonical_copies();
            auto check_growth = [](auto &space) {
                size_t mappings = 0;
                space.visit_slabs([&](const SlabAllocator &) { ++mappings; });
                EXPECT_GE(mappings, 2u);
            };
            check_growth(old);
            check_growth(non_moving);
        }
        auto *current = static_cast<OverflowSlots *>(root);
        auto *empty = static_cast<OverflowSlots *>(edge(current, 0));
        EXPECT_EQ(0u, empty->get_capacity());
        for(size_t index = 0; index < 4; ++index)
        {
            EXPECT_EQ(capacity, current->get_capacity());
            EXPECT_EQ(0u, current->get_size());
            EXPECT_EQ(index % 2 != 0, current->is_non_moving());
            current = static_cast<OverflowSlots *>(edge(current, capacity - 1));
        }
        EXPECT_EQ(root, current);
    }
}  // namespace
