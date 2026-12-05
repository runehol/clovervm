#include "memory/heap_reclamation.h"

#include "memory/managed_frame_roots.h"
#include "memory/native_layout_descriptor.h"
#include "memory/scoped_root.h"
#include "memory/slab_address_registry.h"
#include "memory/slab_allocator.h"
#include "memory/slab_pool.h"
#include "runtime/fatal.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

#include <cassert>
#include <cstdint>

namespace cl
{
    namespace
    {
        class ReclamationContext
        {
        public:
            ReclamationContext(SlabPool &pool, SlabAddressRegistry &registry,
                               std::vector<HeapObject *> &zct)
                : refcounted_slab_pool(pool), slab_registry(registry),
                  current_zct(zct)
            {
            }

            void reclaim_object(HeapObject *obj)
            {
                assert(obj != nullptr);
                assert(obj->lifecycle_state() ==
                       HeapLifecycleState::Reclaiming);
                const ReleaseDescriptor &descriptor =
                    native_layout_descriptor_for(obj->native_layout_id())
                        .release;

                if(auto span = resolve_ordinary_reference_span(obj, descriptor))
                {
                    reclaim_object_value_slots(obj, span->value_offset_words,
                                               span->value_count);
                }
                else
                {
                    assert(descriptor.kind == ReleaseKind::CustomRelease);
                    assert(descriptor.custom_release != nullptr);
                    descriptor.custom_release(obj);
                }

                if(descriptor.destroy != nullptr)
                {
                    descriptor.destroy(obj);
                }

                finish_reclaim_object(obj);
            }

            void remember_release_candidate(SlabAllocator *slab)
            {
                bool inserted = release_candidate_set.insert(slab).second;
                if(inserted)
                {
                    release_candidates.push_back(slab);
                }
            }

            void release_empty_candidate_slabs()
            {
                for(SlabAllocator *slab: release_candidates)
                {
                    ThreadLocalHeap::release_slab_if_empty(
                        &refcounted_slab_pool, &slab_registry, slab);
                }
            }

        private:
            void add_to_current_zero_count_table_if_needed(HeapObject *obj)
            {
                assert(obj != nullptr);
                assert((reinterpret_cast<uintptr_t>(obj) & value_ptr_mask) ==
                       value_refcounted_ptr_tag);
                assert(obj->lifecycle_state() !=
                       HeapLifecycleState::Reclaiming);
                assert(obj->lifecycle_state() != HeapLifecycleState::Dead);
                if(obj->lifecycle_state() == HeapLifecycleState::InZct)
                {
                    return;
                }

                assert(obj->lifecycle_state() == HeapLifecycleState::Normal);
                assert(obj->refcount() == 0);
                obj->set_lifecycle_state(HeapLifecycleState::InZct);
                current_zct.push_back(obj);
            }

            void release_value(Value value)
            {
                if(!value.is_refcounted_ptr())
                {
                    return;
                }

                HeapObject *child = value.as.ptr;
                if(--child->refcount() == 0)
                {
                    add_to_current_zero_count_table_if_needed(child);
                }
            }

            void reclaim_object_value_slots(HeapObject *obj,
                                            uint64_t value_offset_words,
                                            uint64_t value_count)
            {
                Value *slots =
                    reinterpret_cast<Value *>(obj) + value_offset_words;
                for(uint64_t idx = 0; idx < value_count; ++idx)
                {
                    Value value = slots[idx];
                    slots[idx] = Value::not_present();
                    release_value(value);
                }
            }

            void finish_reclaim_object(HeapObject *obj)
            {
                SlabAllocator *slab = slab_registry.find_slab_unlocked(obj);
                if(unlikely(slab == nullptr))
                {
                    fatal("missing slab for heap address");
                }
                obj->set_lifecycle_state(HeapLifecycleState::Dead);
                slab->tracked_bump_clear_valid_object(obj);
                remember_release_candidate(slab);
            }

            SlabPool &refcounted_slab_pool;
            SlabAddressRegistry &slab_registry;
            std::vector<HeapObject *> &current_zct;
            absl::flat_hash_set<SlabAllocator *> release_candidate_set;
            std::vector<SlabAllocator *> release_candidates;
        };

        void process_zero_count_table_entries(
            std::vector<HeapObject *> &zero_count_table,
            const ReclamationRootSet &roots, ReclamationContext &context)
        {
            size_t scan = 0;
            size_t keep = 0;
            while(scan < zero_count_table.size())
            {
                HeapObject *obj = zero_count_table[scan++];
                assert(obj != nullptr);
                assert(obj->lifecycle_state() == HeapLifecycleState::InZct);

                if(obj->refcount() > 0)
                {
                    obj->set_lifecycle_state(HeapLifecycleState::Normal);
                    continue;
                }

                assert(obj->refcount() == 0);
                if(roots.contains(obj))
                {
                    zero_count_table[keep++] = obj;
                    continue;
                }
                obj->set_lifecycle_state(HeapLifecycleState::Reclaiming);
                context.reclaim_object(obj);
            }

            zero_count_table.resize(keep);
        }

        void scan_epoch_slab_bitmaps(
            ThreadLocalHeap &heap, std::vector<HeapObject *> &zero_count_table,
            const ReclamationRootSet &roots, ReclamationContext &context)
        {
            heap.for_each_epoch_slab([&zero_count_table, &roots,
                                      &context](SlabAllocator *slab) {
                slab->tracked_bump_for_each_valid_object(
                    [&zero_count_table, &roots, &context](HeapObject *obj) {
                        assert(obj != nullptr);
                        if(obj->refcount() > 0)
                        {
                            return;
                        }
                        if(obj->lifecycle_state() != HeapLifecycleState::Normal)
                        {
                            return;
                        }

                        assert(obj->refcount() == 0);
                        if(roots.contains(obj))
                        {
                            obj->set_lifecycle_state(HeapLifecycleState::InZct);
                            zero_count_table.push_back(obj);
                            return;
                        }

                        obj->set_lifecycle_state(
                            HeapLifecycleState::Reclaiming);
                        context.reclaim_object(obj);
                    });
            });
        }
    }  // namespace

    void collect_reclamation_roots_from_thread(ReclamationRootSet &roots,
                                               ThreadState &thread)
    {
        auto add_root = [&roots](HeapReferenceSlot slot) {
            roots.add_if_refcounted(slot.load_pointer());
        };
        visit_managed_frame_root_slots(thread, thread.published_frame(),
                                       add_root);
        thread.visit_published_root_slots(add_root);
        thread.visit_native_root_slots(add_root);
        thread.visit_persistent_root_slots(add_root);
    }

    ReclamationRootSet
    collect_reclamation_roots_from_threads(const ThreadStateList &threads)
    {
        ReclamationRootSet roots;
        for(const std::unique_ptr<ThreadState> &thread: threads)
        {
            collect_reclamation_roots_from_thread(roots, *thread);
        }
        return roots;
    }

#ifndef NDEBUG
    void
    validate_zero_count_tables_for_reclamation(const ThreadStateList &threads)
    {
        // One set rejects duplicates within and across tables before any
        // reclamation epoch mutates them. Processing retains its per-entry
        // lifecycle assertions, including for newly enqueued children.
        absl::flat_hash_set<HeapObject *> seen;
        for(const std::unique_ptr<ThreadState> &thread: threads)
        {
            for(HeapObject *obj: thread->zero_count_table)
            {
                assert(obj != nullptr);
                assert(obj->lifecycle_state() == HeapLifecycleState::InZct);
                bool inserted = seen.insert(obj).second;
                assert(inserted && "duplicate heap object in zero count table");
            }
        }
    }
#endif

    void process_thread_reclamation_epoch(ThreadState &thread,
                                          const ReclamationRootSet &roots)
    {
        std::vector<HeapObject *> &zero_count_table = thread.zero_count_table;
        ReclamationContext reclamation_context(
            thread.get_machine()->get_refcounted_slab_pool(),
            thread.get_machine()->slab_address_registry(), zero_count_table);
        ThreadState::ActivationScope active_thread(&thread);
        process_zero_count_table_entries(zero_count_table, roots,
                                         reclamation_context);
        scan_epoch_slab_bitmaps(thread.refcounted_heap, zero_count_table, roots,
                                reclamation_context);
        std::vector<SlabAllocator *> finished_epoch =
            thread.refcounted_heap.finish_reclamation_epoch();
        for(SlabAllocator *slab: finished_epoch)
        {
            slab->tracked_bump_drop_epoch_discovery_pin();
            reclamation_context.remember_release_candidate(slab);
        }
        reclamation_context.release_empty_candidate_slabs();
    }

    void run_heap_reclamation(const ThreadStateList &threads,
                              const ReclamationRootSet &roots)
    {
#ifndef NDEBUG
        validate_zero_count_tables_for_reclamation(threads);
#endif
        for(const std::unique_ptr<ThreadState> &thread: threads)
        {
            process_thread_reclamation_epoch(*thread, roots);
        }
    }

}  // namespace cl
