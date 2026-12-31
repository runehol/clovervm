#ifndef CL_HEAP_HEADER_H
#define CL_HEAP_HEADER_H

#include "memory/native_layout_id.h"
#include "object_model/value_tags.h"

#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace cl
{
    class HeapObject;

    enum class HeapGenerationState : uint8_t
    {
        Young = 0x01,
        Old = 0x02,
        OldRemembered = 0x03,
    };

    // For valid states, only Old has bit 0 clear and only Young has bit 1
    // clear.
    constexpr bool is_unremembered_old(HeapGenerationState state)
    {
        return (static_cast<uint8_t>(state) & 1) == 0;
    }

    constexpr bool is_young(HeapGenerationState state)
    {
        return (static_cast<uint8_t>(state) & 2) == 0;
    }

    static_assert(!is_unremembered_old(HeapGenerationState::Young));
    static_assert(is_unremembered_old(HeapGenerationState::Old));
    static_assert(!is_unremembered_old(HeapGenerationState::OldRemembered));
    static_assert(is_young(HeapGenerationState::Young));
    static_assert(!is_young(HeapGenerationState::Old));
    static_assert(!is_young(HeapGenerationState::OldRemembered));

    // Normal metadata and a generation-preserving forwarding word share
    // storage.
    struct alignas(uintptr_t) HeapHeader
    {
        explicit HeapHeader(NativeLayoutId layout,
                            uint32_t property_slot_count = 0)
            : state_(0), layout_(layout),
              generation_(HeapGenerationState::Young), reserved_(0),
              property_slot_count_(property_slot_count)
        {
            static_assert(offsetof(HeapHeader, state_) == 0);
            static_assert(offsetof(HeapHeader, layout_) == 1);
            static_assert(offsetof(HeapHeader, generation_) == 2);
            static_assert(offsetof(HeapHeader, reserved_) == 3);
            static_assert(offsetof(HeapHeader, property_slot_count_) == 4);
        }

        bool is_forwarded() const { return (state_ & value_ptr_mask) != 0; }

        // On a forwarded header this describes the old source allocation,
        // which was movable even if its destination is non-moving.
        bool is_non_moving() const { return (state_ & non_moving_bit) != 0; }

        void make_non_moving()
        {
            assert(!is_forwarded());
            state_ |= non_moving_bit;
        }

        HeapGenerationState normal_generation() const
        {
            assert(!is_forwarded());
            assert(valid_generation(generation_));
            return generation_;
        }

        // Forwarding overwrites generation_ with address bits. Only the low
        // two bits of the forwarding word retain the source generation.
        HeapGenerationState generation() const
        {
            if(!is_forwarded())
                return normal_generation();
            auto source = static_cast<HeapGenerationState>(
                state_ & forwarded_generation_mask);
            assert(valid_generation(source));
            return source;
        }

        void set_generation(HeapGenerationState state)
        {
            assert(!is_forwarded());
            assert(valid_generation(state));
            generation_ = state;
        }

        NativeLayoutId native_layout() const
        {
            assert(!is_forwarded());
            return layout_;
        }

        uint32_t property_slot_count() const
        {
            assert(!is_forwarded());
            return property_slot_count_;
        }

        void set_property_slot_count(uint32_t count)
        {
            assert(!is_forwarded());
            property_slot_count_ = count;
        }

        HeapObject *forwarding_target() const
        {
            assert(is_forwarded());
            uintptr_t encoded;
            std::memcpy(&encoded, this, sizeof(encoded));
            uintptr_t address = encoded & ~uintptr_t{forwarded_generation_mask};
            [[maybe_unused]] uintptr_t tag = address & value_tag_mask;
            assert(tag == value_identity_ptr_tag ||
                   tag == value_collectible_ptr_tag ||
                   tag == value_immortal_ptr_tag);
            auto *target = reinterpret_cast<HeapObject *>(address);
            assert(target != nullptr);
            return target;
        }

        // Collector-only: only source generation survives this store. It must
        // not copy spare bits into the target address.
        void install_forwarding_target(HeapObject *target)
        {
            assert(!is_forwarded());
            assert(!is_non_moving());
            assert(target != nullptr);
            uintptr_t address = reinterpret_cast<uintptr_t>(target);
            [[maybe_unused]] uintptr_t tag = address & value_tag_mask;
            assert(tag == value_identity_ptr_tag ||
                   tag == value_collectible_ptr_tag ||
                   tag == value_immortal_ptr_tag);
            uintptr_t encoded =
                address | static_cast<uintptr_t>(normal_generation());
            std::memcpy(this, &encoded, sizeof(encoded));
        }

    private:
        static constexpr bool valid_generation(HeapGenerationState state)
        {
            return state >= HeapGenerationState::Young &&
                   state <= HeapGenerationState::OldRemembered;
        }

        static constexpr uint8_t forwarded_generation_mask = 0x03;
        static constexpr uint8_t non_moving_bit = 0x04;
        uint8_t state_;
        NativeLayoutId layout_;
        HeapGenerationState generation_;
        [[maybe_unused]] uint8_t reserved_;
        uint32_t property_slot_count_;
    };

    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(HeapObject *) == sizeof(uint64_t));
    static_assert((value_identity_ptr_tag & 0x07) == 0);
    static_assert((value_collectible_ptr_tag & 0x07) == 0);
    static_assert((value_immortal_ptr_tag & 0x07) == 0);
    static_assert(sizeof(HeapHeader) == 8);
    static_assert(sizeof(uintptr_t) == sizeof(HeapHeader));
    static_assert(alignof(HeapHeader) == 8);
    static_assert(std::is_standard_layout_v<HeapHeader>);
    static_assert(std::is_trivially_copyable_v<HeapHeader>);
    static_assert(std::is_trivially_destructible_v<HeapHeader>);
}  // namespace cl

#endif  // CL_HEAP_HEADER_H
