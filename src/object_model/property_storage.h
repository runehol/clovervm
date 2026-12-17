#ifndef CL_PROPERTY_STORAGE_H
#define CL_PROPERTY_STORAGE_H

#include "gc/write_barrier.h"
#include "object_model/overflow_slots.h"
#include "object_model/value.h"

namespace cl
{
    ALWAYSINLINE void Object::write_storage_location(ThreadState *thread,
                                                     StorageLocation location,
                                                     Value value)
    {
        switch(location.kind)
        {
            case StorageKind::Inline:
                ensure_write_barrier<BarrierStrategy::ChildFirst>(thread, this,
                                                                  value);
                inline_slot_base()[location.physical_idx] = value;
                return;
            case StorageKind::Overflow:
                {
                    OverflowSlots *overflow_slots = get_overflow_slots();
                    assert(overflow_slots != nullptr);
                    assert(uint32_t(location.physical_idx) <
                           overflow_slots->get_size());
                    ensure_write_barrier<BarrierStrategy::ChildFirst>(
                        thread, overflow_slots, value);
                    overflow_slots->slot_value_base()[location.physical_idx] =
                        value;
                    return;
                }
        }
        __builtin_unreachable();
    }
}  // namespace cl

#endif  // CL_PROPERTY_STORAGE_H
