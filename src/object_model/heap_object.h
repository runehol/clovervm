#ifndef CL_HEAP_OBJECT_H
#define CL_HEAP_OBJECT_H

#include "object_model/heap_header.h"

#include <cassert>
#include <cstdint>
#include <type_traits>

namespace cl
{
    enum class Mobility : uint8_t
    {
        Stable,
        Movable,
    };

    // Representation-level operations belong to the contained HeapHeader,
    // never to the complete HeapObject or any of its subclasses.
    class HeapObject
    {
    public:
        static constexpr Mobility mobility = Mobility::Movable;
        // Includes edges installed by base and member constructors.
        static constexpr bool may_initialize_young_references = true;

        HeapObject() : header_(NativeLayoutId::Invalid) {}

        explicit HeapObject(NativeLayoutId layout,
                            uint32_t property_slot_count = 0)
            : header_(layout, property_slot_count)
        {
            assert(layout != NativeLayoutId::Invalid);
        }

        NativeLayoutId native_layout_id() const
        {
            return header_.native_layout();
        }

        uint32_t property_slot_count() const
        {
            return header_.property_slot_count();
        }

        void set_property_slot_count(uint32_t count)
        {
            header_.set_property_slot_count(count);
        }

        HeapGenerationState normal_generation_state() const
        {
            return header_.normal_generation();
        }

        HeapGenerationState generation_state() const
        {
            return header_.generation();
        }

        void set_generation_state(HeapGenerationState state)
        {
            header_.set_generation(state);
        }

        bool is_forwarded() const { return header_.is_forwarded(); }

        bool is_non_moving() const { return header_.is_non_moving(); }

        void make_non_moving() { header_.make_non_moving(); }

        HeapObject *forwarding_target() const
        {
            return header_.forwarding_target();
        }

        void install_forwarding_target(HeapObject *target)
        {
            header_.install_forwarding_target(target);
        }

    private:
        HeapHeader header_;
    };

    static_assert(sizeof(HeapObject) == 8);
    static_assert(alignof(HeapObject) == alignof(HeapHeader));
    static_assert(std::is_standard_layout_v<HeapObject>);
    static_assert(std::is_trivially_copyable_v<HeapObject>);
    static_assert(std::is_trivially_destructible_v<HeapObject>);
}  // namespace cl

#endif  // CL_HEAP_OBJECT_H
