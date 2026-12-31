#ifndef CL_TEST_THREAD_ROOTS_H
#define CL_TEST_THREAD_ROOTS_H

#include "memory/managed_frame_roots.h"
#include "memory/native_root_slots.h"
#include "object_model/value_tags.h"
#include <absl/container/flat_hash_set.h>
#include <cstdint>

namespace cl::test
{
    // Inspect published identities without dereferencing the targets.
    inline absl::flat_hash_set<HeapObject *>
    collect_thread_roots(ThreadState &thread)
    {
        absl::flat_hash_set<HeapObject *> roots;
        auto add = [&](HeapReferenceSlot slot) {
            HeapObject *object = slot.load_pointer();
            if((reinterpret_cast<uintptr_t>(object) & value_ptr_mask) ==
               value_collectible_ptr_tag)
                roots.insert(object);
        };
        if(thread.managed_entry_depth())
            visit_native_stack_root_slots(
                NativeStackWalk::from_native_safepoint(), add);
        else
            visit_managed_frame_root_slots(thread, thread.published_frame(),
                                           add);
        thread.visit_published_root_slots(add);
        thread.visit_native_root_slots(add);
        thread.visit_persistent_root_slots(add);
        return roots;
    }
}  // namespace cl::test

#endif  // CL_TEST_THREAD_ROOTS_H
