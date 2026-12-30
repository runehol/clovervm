#include "builtin_types/weak_reference.h"
#include "gc/clover_heap_adapter.h"
#include "gc/evacuation_destinations.h"
#include "gc/evacuation_sources.h"
#include "gc/remembered_set.h"
#include "gc/stable_spaces.h"
#include "gc/tracing_collector.h"
#include "gc_stable_destination.h"
#include "memory/bump_heap.h"
#include "memory/heap_constants.h"
#include "memory/heap_construction.h"
#include "memory/native_layout_descriptor.h"
#include "memory/slab_pool.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "runtime/expanded_call.h"
#include "runtime/fatal.h"
#include "test_helpers.h"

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

    // These fixture objects need no native destruction, so the test can
    // discard their raw storage after destructive forwarding.
    OverflowSlots *make_slots(auto &space, uint32_t capacity,
                              HeapGenerationState generation)
    {
        auto *object = construct_object<OverflowSlots>(space, 0u, capacity);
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
        // Never ask a forwarded source for layout or property slot count.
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

    struct CollectionRecord
    {
        using Object = HeapObject;
        using Slot = HeapReferenceSlot;

        struct Observer
        {
            CollectionRecord &record;
            void on_scan(Object *object) const
            {
                EXPECT_FALSE(object->is_forwarded());
                ++record.scans_[object];
            }
            void on_copy(Object *source, Object *copy) const
            {
                EXPECT_FALSE(source->is_forwarded());
                record.copies_.push_back(copy);
            }
        };

        size_t scan_count(Object *object) const
        {
            auto found = scans_.find(object);
            return found == scans_.end() ? 0 : found->second;
        }

        std::span<Object *const> copies() const { return copies_; }

        void expect_canonical_copies(const CloverHeapAdapter &adapter,
                                     const EvacuationSources &sources) const
        {
            for(Object *copy: copies_)
            {
                EXPECT_FALSE(copy->is_forwarded());
                EXPECT_EQ(HeapGenerationState::Old, copy->generation_state());
                EXPECT_EQ(1u, scan_count(copy));
                EXPECT_EQ(adapter.is_selected(copy), adapter.is_marked(copy));
                EXPECT_FALSE(sources.contains(copy));
                visit_strong_reference_slots(copy, [&](Slot slot) {
                    if(Object *target = slot.load_pointer())
                    {
                        EXPECT_FALSE(sources.contains(target));
                    }
                });
            }
        }

    private:
        absl::flat_hash_map<Object *, size_t> scans_;
        std::vector<Object *> copies_;
    };

    TEST(GCRealLayoutEvacuation, MinorUsesRememberedSlotsAndRetainsDestinations)
    {
        SlabPool pool;
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        auto *old_owner = make_slots(old, 1, HeapGenerationState::Old);
        auto *fixed_owner = make_slots(non_moving, 1, HeapGenerationState::Old);
        fixed_owner->make_non_moving();
        HeapObject *root = old_owner;
        HeapObject *fixed_root = fixed_owner;
        auto *uncollected = make_slots(non_moving, 0, HeapGenerationState::Old);
        uncollected->make_non_moving();
        WeakRoot weak_stable{uncollected};
        RememberedSet remembered;
        WeakRoot dead{nullptr};
        {
            BumpHeap nursery(pool, value_collectible_ptr_tag);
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
                EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
            EvacuationSources sources(spaces);
            EvacuationDestinations destinations(old, values, non_moving);
            auto placement = [second](HeapObject *object) {
                return object == second ? CopyDestination::Stable
                                        : CopyDestination::Old;
            };
            CloverHeapAdapter adapter(
                nullptr, CloverHeapAdapter::Evacuation{sources, destinations,
                                                       placement});
            CollectionRecord record;
            TracingCollector collection(adapter,
                                        CollectionRecord::Observer{record});
            collection.add_weak_root(dead.unit());
            collection.add_weak_root(weak_stable.unit());
            collection.add_root(HeapReferenceSlot(&root));
            collection.add_root(HeapReferenceSlot(&fixed_root));
            collection.drain();
            EXPECT_TRUE(record.copies().empty());
            remembered.for_each_owner([&](HeapObject *owner) {
                collection.add_remembered_owner(owner);
            });
            collection.finish();
            remembered.reset();
            ASSERT_EQ(2u, record.copies().size());
            record.expect_canonical_copies(adapter, sources);
            EXPECT_EQ(1u, record.scan_count(old_owner));
            EXPECT_EQ(1u, record.scan_count(fixed_owner));
            ASSERT_TRUE(first->is_forwarded());
            ASSERT_TRUE(second->is_forwarded());
            EXPECT_EQ(first->forwarding_target(), edge(old_owner, 0));
            EXPECT_EQ(second->forwarding_target(), edge(fixed_owner, 0));
            EXPECT_TRUE(sources.contains(first));
            EXPECT_TRUE(sources.contains(second));
            expect_unchanged_payload(first, first_before);
            expect_unchanged_payload(second, second_before);
            EXPECT_EQ(nullptr, dead.target);
            EXPECT_EQ(2u, dead.repairs);
            EXPECT_EQ(uncollected, weak_stable.target);
            EXPECT_EQ(1u, weak_stable.repairs);
            EXPECT_EQ(0u, record.scan_count(uncollected));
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
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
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
                BumpHeap nursery(pool, value_collectible_ptr_tag);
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
                    // The handoff leaves the retiring set empty.
                    // NOLINTNEXTLINE(bugprone-use-after-move)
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

                std::array spaces{EvacuationSource{&nursery.space(),
                                                   HeapGenerationState::Young}};
                EvacuationSources sources(spaces);
                EvacuationDestinations destinations(old, values, non_moving);
                auto placement = [](HeapObject *) {
                    return CopyDestination::Old;
                };
                CloverHeapAdapter adapter(
                    nullptr, CloverHeapAdapter::Evacuation{
                                 sources, destinations, placement});
                CollectionRecord record;
                TracingCollector collection(adapter,
                                            CollectionRecord::Observer{record});
                WeakRoot weak_dead{dead};
                collection.add_weak_root(weak_dead.unit());
                remembered.for_each_owner([&](HeapObject *object) {
                    collection.add_remembered_owner(object);
                });
                collection.finish();
                remembered.reset();
                EXPECT_EQ(1u, record.copies().size());
                record.expect_canonical_copies(adapter, sources);
                EXPECT_FALSE(dead->is_forwarded());
                EXPECT_EQ(nullptr, weak_dead.target);
                EXPECT_EQ(edge(owner, 1), edge(fixed, 0));
            }
            EXPECT_TRUE(remembered.empty());
            for(OverflowSlots *object: owners)
            {
                EXPECT_EQ(HeapGenerationState::Old, object->generation_state());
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
        BumpHeap next_old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        BumpHeap nursery(pool, value_collectible_ptr_tag);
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
            EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
        EvacuationSources sources(spaces);
        EvacuationDestinations destinations(next_old, values, stable);
        auto placement = [](HeapObject *) { return CopyDestination::Stable; };
        StableSpaces selected({&stable});
        const auto &free_slots = slab->stable_scratch_bitmap();
        CloverHeapAdapter adapter(
            &selected,
            CloverHeapAdapter::Evacuation{sources, destinations, placement});
        EXPECT_FALSE(adapter.is_marked(dead));
        CollectionRecord record;
        TracingCollector collection(adapter,
                                    CollectionRecord::Observer{record});
        collection.add_weak_root(weak.unit());
        collection.add_root(HeapReferenceSlot(&root));
        EXPECT_TRUE(adapter.is_marked(owner));
        EXPECT_TRUE(free_slots.test(2));
        collection.drain();

        ASSERT_EQ(1u, record.copies().size());
        ASSERT_TRUE(young->is_forwarded());
        auto *copy = static_cast<OverflowSlots *>(young->forwarding_target());
        ASSERT_EQ(record.copies().front(), copy);
        ASSERT_TRUE(copy->is_non_moving());
        ASSERT_EQ(2u, slab->stable_slot_index(reinterpret_cast<char *>(copy)));
        EXPECT_EQ(owner, root);
        EXPECT_EQ(copy, edge(owner, 0));
        EXPECT_EQ(copy, edge(copy, 0));
        EXPECT_EQ(1u, record.scan_count(owner));
        record.expect_canonical_copies(adapter, sources);
        EXPECT_EQ(0u, record.scan_count(dead));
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
        // Retire the raw victim and unused probe together.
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
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        EvacuationDestinations destinations(old, values, stable);
        auto placement = [](HeapObject *) { return CopyDestination::Stable; };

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
            BumpHeap nursery(pool, value_collectible_ptr_tag);
            auto *a = make_slots(nursery, capacity, HeapGenerationState::Young);
            auto *b = make_slots(nursery, capacity, HeapGenerationState::Young);
            auto *large = make_slots(nursery, 9000, HeapGenerationState::Young);
            connect(owner, 0, a);
            connect(a, 0, b);
            connect(a, 1, b);
            connect(b, 0, large);
            connect(large, 0, a);

            std::array spaces{
                EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
            EvacuationSources sources(spaces);
            StableSpaces selected({&stable});
            CloverHeapAdapter adapter(
                &selected, CloverHeapAdapter::Evacuation{sources, destinations,
                                                         placement});
            CollectionRecord record;
            TracingCollector collection(adapter,
                                        CollectionRecord::Observer{record});
            weak.target = large;
            collection.add_weak_root(weak.unit());
            collection.add_weak_root(victim.unit());
            collection.add_root(HeapReferenceSlot(&root));
            collection.drain();
            for(auto *source: {a, b, large})
            {
                ASSERT_TRUE(source->is_forwarded());
                HeapObject *alias = source;
                collection.add_root(HeapReferenceSlot(&alias));
                EXPECT_EQ(source->forwarding_target(), alias);
                collection.add_root(HeapReferenceSlot(&alias));
            }
            collection.finish();
            ASSERT_EQ(3u, record.copies().size());
            record.expect_canonical_copies(adapter, sources);
            EXPECT_EQ(original,
                      SlabAllocator::from_object(a->forwarding_target()));
            EXPECT_TRUE(adapter.is_selected(a->forwarding_target()));
            EXPECT_FALSE(adapter.is_selected(b->forwarding_target()));
            EXPECT_FALSE(adapter.is_selected(large->forwarding_target()));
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
        EvacuationSources empty({});
        StableSpaces next({&stable});
        CloverHeapAdapter adapter(&next, CloverHeapAdapter::Evacuation{
                                             empty, destinations, placement});
        TracingCollector collection(adapter);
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

    TEST(GCRealLayoutEvacuation, FullRepairsImmortalOwnerWithoutSweepingIt)
    {
        SlabPool pool;
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap stable(pool);
        auto cleanup = test::retire_stable_on_exit(stable);
        test::VmTestContext context;
        auto *immortal =
            context.vm().make_immortal_internal_raw<OverflowSlots>(0u, 2u);
        auto *peer =
            context.vm().make_immortal_internal_raw<OverflowSlots>(0u, 1u);
        connect(immortal, 1, peer);
        connect(peer, 0, immortal);
        HeapObject *root = peer;
        auto *live = make_slots(stable, 1, HeapGenerationState::Old);
        auto *dead = make_slots(stable, 1, HeapGenerationState::Old);
        live->make_non_moving();
        dead->make_non_moving();
        live->slot_value_base()[0] = Value::from_smi(42);
        WeakRoot weak_immortal{immortal};
        WeakRoot weak_dead{dead};
        {
            BumpHeap nursery(pool, value_collectible_ptr_tag);
            auto *young = make_slots(nursery, 1, HeapGenerationState::Young);
            connect(immortal, 0, young);
            connect(young, 0, live);

            std::array spaces{
                EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
            EvacuationSources sources(spaces);
            StableSpaces selected({&stable});
            EvacuationDestinations destinations(old, values, stable);
            auto placement = [](HeapObject *) { return CopyDestination::Old; };
            CloverHeapAdapter adapter(
                &selected, CloverHeapAdapter::Evacuation{sources, destinations,
                                                         placement});
            CollectionRecord record;
            TracingCollector collection(adapter,
                                        CollectionRecord::Observer{record});
            collection.add_weak_root(weak_immortal.unit());
            collection.add_weak_root(weak_dead.unit());
            // Only scanning the immortal owner's outgoing edge can reach
            // the nursery object and, through it, the stable survivor.
            ASSERT_TRUE(adapter.is_selected(immortal));
            EXPECT_EQ(0u, record.scan_count(immortal));
            EXPECT_TRUE(record.copies().empty());
            collection.drain();
            EXPECT_FALSE(adapter.is_marked(immortal));
            EXPECT_EQ(0u, record.scan_count(immortal));
            collection.add_root(HeapReferenceSlot(&root));
            collection.add_root(HeapReferenceSlot(&root));
            collection.finish();
            EXPECT_EQ(1u, record.scan_count(peer));
            EXPECT_EQ(1u, record.scan_count(immortal));
            EXPECT_TRUE(adapter.is_marked(immortal));
            EXPECT_FALSE(immortal->is_forwarded());
            ASSERT_EQ(1u, record.copies().size());
            record.expect_canonical_copies(adapter, sources);
            ASSERT_TRUE(young->is_forwarded());
            ASSERT_EQ(young->forwarding_target(), edge(immortal, 0));
            EXPECT_TRUE(adapter.is_marked(live));
            EXPECT_EQ(1u, record.scan_count(live));
            EXPECT_EQ(1u, weak_immortal.repairs);
            EXPECT_EQ(2u, weak_dead.repairs);
            size_t retired = 0;
            selected.sweep([&](char *slot) {
                EXPECT_EQ(nullptr, weak_dead.target);
                EXPECT_EQ(reinterpret_cast<char *>(dead), slot);
                ++retired;
            });
            EXPECT_EQ(1u, retired);
        }
        EXPECT_EQ(immortal, weak_immortal.target);
        EXPECT_TRUE(heap_ptr_is_immortal(immortal));
        auto *copy = static_cast<OverflowSlots *>(edge(immortal, 0));
        ASSERT_EQ(live, edge(copy, 0));
        EXPECT_EQ(Value::from_smi(42), live->get(0));
    }

    TEST(GCRealLayoutEvacuation, FullDestroysStableResourcesBeforeReuse)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        ThreadState *thread = context.thread();
        ThreadState::ActivationScope activation(thread);
        SlabPool pool;
        StableHeap stable(pool);
        auto cleanup = test::retire_stable_on_exit(stable);
        StableHeap other(pool);
        auto cleanup_other = test::retire_stable_on_exit(other);

        // The children live in the VM heap, outside this sweep selection.
        auto name = vm.get_or_create_interned_string_value(L"fixture");
        auto make_code = [&] {
            auto *code = construct_object<CodeObject>(
                stable, vm.code_class(), nullptr, vm.global_builtins_module(),
                nullptr, name);
            // Even for a native destructor, placement belongs to the caller.
            EXPECT_FALSE(code->is_non_moving());
            code->make_non_moving();
            auto child = thread->make_object_value<String>(L"keyword");
            code->constant_table.emplace_back(child.raw_value());
            auto &cache =
                code->inline_caches.expanded_call_caches.emplace_back();
            cache.binding_plan = std::make_unique<ExpandedCallCachedPlan>();
            cache.binding_plan->keyword_names.emplace_back(child);
            return code;
        };
        auto *dead = make_code();
        auto *live = make_code();
        auto *code_slab = SlabAllocator::from_object(dead);
        ASSERT_EQ(code_slab, SlabAllocator::from_object(live));
        auto *live_child = live->constant_table.front().value().as.ptr;
        auto *shape = construct_object<Shape>(
            other, TValue<ClassObject>::from_oop(vm.object_class()), 0, 0, 0,
            shape_flag(ShapeFlag::None), 0);
        shape->make_non_moving();
        // Keep a nonempty transition vector to destroy, without an inverse
        // edge from the VM heap into this isolated sweep selection.
        shape->derive_transition(thread, name, ShapeTransitionVerb::Add,
                                 descriptor_flag(DescriptorFlag::StableSlot));

        // The dead cycle crosses heaps and includes a dedicated mapping.
        auto *small = make_slots(stable, 1, HeapGenerationState::Old);
        auto *large = make_slots(other, DefaultSlabSize / sizeof(Value) + 1,
                                 HeapGenerationState::Old);
        small->make_non_moving();
        large->make_non_moving();
        connect(small, 0, large);
        connect(large, 0, small);
        {
            StableSpaces selected({&stable, &other});
            CloverHeapAdapter adapter(&selected);
            TracingCollector collection(adapter);
            WeakRoot weak{dead};
            collection.add_weak_root(weak.unit());
            HeapObject *root = live;
            collection.add_root(HeapReferenceSlot(&root));
            collection.drain();
            EXPECT_EQ(dead, weak.target);
            collection.finish();
            std::unordered_set<HeapObject *> pending{dead, shape, small, large};
            selected.sweep([&](char *slot) {
                EXPECT_EQ(nullptr, weak.target);
                EXPECT_TRUE(code_slab->is_participating_in_collection());
                EXPECT_TRUE(pool.contains_active_address_for_testing(shape));
                EXPECT_TRUE(pool.contains_active_address_for_testing(small));
                EXPECT_TRUE(pool.contains_active_address_for_testing(large));
                ASSERT_EQ(1u,
                          pending.erase(reinterpret_cast<HeapObject *>(slot)));
                destroy_stable_object(slot);
            });
            EXPECT_TRUE(pending.empty());
        }
        EXPECT_FALSE(pool.contains_active_address_for_testing(shape));
        EXPECT_FALSE(pool.contains_active_address_for_testing(small));
        EXPECT_FALSE(pool.contains_active_address_for_testing(large));
        EXPECT_EQ(live_child, live->constant_table.front().value().as.ptr);
        EXPECT_EQ(live_child, live->inline_caches.expanded_call_caches.front()
                                  .binding_plan->keyword_names.front()
                                  .extract());

        auto *replacement = make_code();
        EXPECT_EQ(dead, replacement);
        // Shutdown sweeps a fresh selection without marking any survivors.
        StableSpaces selected({&stable, &other});
        std::unordered_set<HeapObject *> pending{live, replacement};
        selected.sweep([&](char *slot) {
            ASSERT_EQ(1u, pending.erase(reinterpret_cast<HeapObject *>(slot)));
            destroy_stable_object(slot);
        });
        EXPECT_TRUE(pending.empty());
        EXPECT_FALSE(pool.contains_active_address_for_testing(live));
    }

    TEST(GCRealLayoutEvacuation, FullRepairsMixedCyclesAndRealWeakRoots)
    {
        SlabPool pool;
        BumpHeap next_old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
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
            BumpHeap nursery(pool, value_collectible_ptr_tag);
            BumpHeap previous_old(pool, value_collectible_ptr_tag);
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
                EvacuationSource{&nursery.space(), HeapGenerationState::Young},
                EvacuationSource{&previous_old.space(),
                                 HeapGenerationState::Old}};
            EvacuationSources sources(spaces);
            StableSpaces selected({&non_moving});
            EvacuationDestinations destinations(next_old, values, non_moving);
            auto placement = [second](HeapObject *object) {
                return object == second ? CopyDestination::Stable
                                        : CopyDestination::Old;
            };
            CloverHeapAdapter adapter(
                &selected, CloverHeapAdapter::Evacuation{sources, destinations,
                                                         placement});
            CollectionRecord record;
            TracingCollector collection(adapter,
                                        CollectionRecord::Observer{record});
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
            ASSERT_EQ(3u, record.copies().size());
            record.expect_canonical_copies(adapter, sources);
            EXPECT_EQ(1u, record.scan_count(owner));
            EXPECT_EQ(0u, record.scan_count(dead_fixed));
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
        constexpr uint32_t capacity = 65536;
        SlabPool pool;
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap non_moving(pool);
        auto cleanup = test::retire_stable_on_exit(non_moving);
        HeapObject *root;
        {
            BumpHeap nursery(pool, value_collectible_ptr_tag);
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
                EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
            EvacuationSources sources(spaces);
            EvacuationDestinations destinations(old, values, non_moving);
            auto placement = [&](HeapObject *object) {
                return object == objects[1] || object == objects[3]
                           ? CopyDestination::Stable
                           : CopyDestination::Old;
            };
            CloverHeapAdapter adapter(
                nullptr, CloverHeapAdapter::Evacuation{sources, destinations,
                                                       placement});
            CollectionRecord record;
            TracingCollector collection(adapter,
                                        CollectionRecord::Observer{record});
            collection.add_root(HeapReferenceSlot(&root));
            collection.finish();
            ASSERT_EQ(5u, record.copies().size());
            record.expect_canonical_copies(adapter, sources);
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

    TEST(GCRealLayoutEvacuation, MinorScansImmortalOnlyAsRememberedOwner)
    {
        test::VmTestContext context;
        auto *owner =
            context.vm().make_immortal_internal_raw<OverflowSlots>(0u, 1u);
        SlabPool pool;
        BumpHeap nursery(pool, value_collectible_ptr_tag);
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap stable(pool);
        auto *young = make_slots(nursery, 0, HeapGenerationState::Young);
        connect(owner, 0, young);
        HeapObject *root = owner;
        std::array spaces{
            EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
        EvacuationSources sources(spaces);
        EvacuationDestinations destinations(old, values, stable);
        auto placement = [](HeapObject *) { return CopyDestination::Old; };
        CloverHeapAdapter adapter(
            nullptr,
            CloverHeapAdapter::Evacuation{sources, destinations, placement});
        CollectionRecord record;
        TracingCollector collection(adapter,
                                    CollectionRecord::Observer{record});
        collection.add_root(HeapReferenceSlot(&root));
        collection.drain();
        EXPECT_EQ(0u, record.scan_count(owner));
        EXPECT_FALSE(young->is_forwarded());
        collection.add_remembered_owner(owner);
        collection.finish();
        EXPECT_EQ(1u, record.scan_count(owner));
        EXPECT_FALSE(adapter.is_marked(owner));
        ASSERT_TRUE(young->is_forwarded());
        EXPECT_EQ(young->forwarding_target(), edge(owner, 0));
        record.expect_canonical_copies(adapter, sources);
    }

    TEST(GCRealLayoutEvacuation,
         RememberedWeakReferencesDoNotRetainYoungTargets)
    {
        test::VmTestContext context;
        auto &vm = context.vm();
        SlabPool pool;
        BumpHeap nursery(pool, value_collectible_ptr_tag);
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap stable(pool);
        auto *live = construct_object<Instance>(nursery, vm.object_class());
        auto *dead = construct_object<Instance>(nursery, vm.object_class());
        live->set_generation_state(HeapGenerationState::Young);
        dead->set_generation_state(HeapGenerationState::Young);
        auto *first = vm.make_immortal_object_raw<WeakReference>(live);
        auto *second = vm.make_immortal_object_raw<WeakReference>(dead);
        visit_strong_reference_slots(second, [&](HeapReferenceSlot slot) {
            EXPECT_NE(dead, slot.load_pointer());
        });
        std::array spaces{
            EvacuationSource{&nursery.space(), HeapGenerationState::Young}};
        EvacuationSources sources(spaces);
        EvacuationDestinations destinations(old, values, stable);
        auto placement = [](HeapObject *) { return CopyDestination::Old; };
        CloverHeapAdapter adapter(
            nullptr,
            CloverHeapAdapter::Evacuation{sources, destinations, placement});
        TracingCollector collection(adapter);
        collection.add_remembered_owner(first);
        collection.add_remembered_owner(second);
        EXPECT_FALSE(live->is_forwarded());
        EXPECT_FALSE(dead->is_forwarded());
        HeapObject *alias = live;
        collection.add_root(HeapReferenceSlot(&alias));
        collection.finish();
        ASSERT_TRUE(live->is_forwarded());
        EXPECT_EQ(alias, first->dereference().as.ptr);
        EXPECT_FALSE(dead->is_forwarded());
        EXPECT_EQ(Value::None(), second->dereference());
    }

    TEST(GCRealLayoutEvacuation, FullKeepsWeakOnlyImmortalWithoutScanningIt)
    {
        test::VmTestContext context;
        auto *owner =
            context.vm().make_immortal_internal_raw<OverflowSlots>(0u, 1u);
        connect(owner, 0, owner);
        WeakRoot weak{owner};
        SlabPool pool;
        BumpHeap old(pool, value_collectible_ptr_tag);
        BumpHeap values(pool, value_identity_ptr_tag);
        StableHeap stable(pool);
        EvacuationSources sources({});
        StableSpaces selected({});
        EvacuationDestinations destinations(old, values, stable);
        auto placement = [](HeapObject *) { return CopyDestination::Old; };
        CloverHeapAdapter adapter(
            &selected,
            CloverHeapAdapter::Evacuation{sources, destinations, placement});
        CollectionRecord record;
        TracingCollector collection(adapter,
                                    CollectionRecord::Observer{record});
        ASSERT_TRUE(adapter.is_selected(owner));
        collection.add_weak_root(weak.unit());
        collection.finish();
        EXPECT_EQ(owner, weak.target);
        EXPECT_EQ(1u, weak.repairs);
        EXPECT_TRUE(adapter.is_alive(owner));
        EXPECT_FALSE(adapter.is_marked(owner));
        EXPECT_EQ(0u, record.scan_count(owner));
    }
}  // namespace
