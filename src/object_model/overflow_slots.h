#ifndef CL_OVERFLOW_SLOTS_H
#define CL_OVERFLOW_SLOTS_H

#include "memory/native_layout_declarations.h"
#include "object_model/value.h"
#include <algorithm>
#include <cstdint>

namespace cl
{
    class OverflowSlots : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::OverflowSlots;

        OverflowSlots(uint32_t size, uint32_t capacity);

        static size_t allocation_size_for(uint32_t capacity)
        {
            return sizeof(OverflowSlots) +
                   sizeof(Value) * std::max<uint32_t>(capacity, 1) -
                   sizeof(Value);
        }
        static size_t allocation_size_for(uint32_t size, uint32_t capacity)
        {
            (void)size;
            return allocation_size_for(capacity);
        }

        static size_t object_size_in_bytes(const OverflowSlots *overflow_slots)
        {
            return allocation_size_for(overflow_slots->get_capacity());
        }
        static constexpr size_t slots_offset()
        {
            return CL_OFFSETOF(OverflowSlots, slots);
        }

        static size_t copy_size_in_bytes(const OverflowSlots *overflow_slots)
        {
            return slots_offset() +
                   sizeof(Value) * overflow_slots->get_capacity();
        }

        uint32_t get_size() const { return size; }
        uint32_t get_capacity() const { return property_slot_count(); }
        void set_size(uint32_t new_size)
        {
            assert(new_size <= get_capacity());
            size = new_size;
        }

        Value *slot_value_base() { return slots; }
        const Value *slot_value_base() const { return slots; }

        Value get(uint32_t slot_idx) const
        {
            assert(slot_idx < get_capacity());
            return slots[slot_idx];
        }

        void set(ThreadState *thread, uint32_t slot_idx, Value value);

    private:
        uint32_t size;
        Value slots[1];

    public:
        CL_DECLARE_DYNAMIC_PROPERTY_COUNT_VALUE_SPAN(OverflowSlots, slots, 0);
        CL_DECLARE_CUSTOM_OBJECT_SIZE(OverflowSlots,
                                      OverflowSlots::object_size_in_bytes);
        CL_DECLARE_CUSTOM_COPY_SIZE(OverflowSlots,
                                    OverflowSlots::copy_size_in_bytes);
    };

}  // namespace cl

#endif  // CL_OVERFLOW_SLOTS_H
