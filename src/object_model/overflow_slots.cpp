#include "object_model/overflow_slots.h"

namespace cl
{
    OverflowSlots::OverflowSlots(uint32_t _size, uint32_t _capacity)
        : HeapObject(native_layout, _capacity), size(_size)
    {
        assert(size <= get_capacity());
        for(uint32_t slot_idx = 0; slot_idx < get_capacity(); ++slot_idx)
        {
            slots[slot_idx] = Value::not_present();
        }
    }

    void OverflowSlots::set(uint32_t slot_idx, Value value)
    {
        assert(slot_idx < get_capacity());
        // TODO(write-barrier): Remember this OverflowSlots object on
        // an old-to-young store.
        slots[slot_idx] = value;
    }

}  // namespace cl
