#include "memory/heap_reclamation.h"

#include "memory/managed_frame_roots.h"
#include "memory/scoped_root.h"
#include "runtime/thread_state.h"

#include <cassert>
#include <cstdint>

namespace cl
{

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

}  // namespace cl
