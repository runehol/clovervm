#include "object_model/overflow_slots.h"
#include "gc/write_barrier.h"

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

    void OverflowSlots::set(ThreadState *thread, uint32_t slot_idx, Value value)
    {
        assert(slot_idx < get_capacity());
        ensure_write_barrier<BarrierStrategy::ChildFirst>(thread, this, value);
        slots[slot_idx] = value;
    }

}  // namespace cl
