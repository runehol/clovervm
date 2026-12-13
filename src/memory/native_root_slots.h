#ifndef CL_NATIVE_ROOT_SLOTS_H
#define CL_NATIVE_ROOT_SLOTS_H

#include "memory/heap_reference_slot.h"
#include "memory/root_policy.h"
#include "runtime/thread_state.h"

namespace cl
{
    template <typename Visitor>
    void ThreadState::visit_native_root_slots(Visitor &&visitor) const
    {
        for(auto *node = stack_roots_; node; node = node->previous_)
            visitor(HeapReferenceSlot(&node->cell_));
        for(const auto &entry: registered_roots_)
            visitor(HeapReferenceSlot(entry.first));
    }
}  // namespace cl

#endif  // CL_NATIVE_ROOT_SLOTS_H
