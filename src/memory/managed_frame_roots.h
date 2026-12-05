#ifndef CL_MANAGED_FRAME_ROOTS_H
#define CL_MANAGED_FRAME_ROOTS_H

#include "memory/heap_reference_slot.h"

namespace cl
{
    class ThreadState;
    struct SafepointScanRecord;

    // The record describes this thread's current committed frame or an idle
    // stack. Frame layout and links stay valid throughout the visit. Visit
    // the record's accumulator and active code separately.
    void visit_managed_frame_root_slots(const ThreadState &thread,
                                        const SafepointScanRecord &record,
                                        StrongSlotVisitor visitor);
}  // namespace cl

#endif  // CL_MANAGED_FRAME_ROOTS_H
