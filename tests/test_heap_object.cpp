#include "builtin_types/float.h"
#include "object_model/heap_header.h"
#include "object_model/heap_object.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

using namespace cl;

namespace
{
    using HeaderBytes = std::array<uint8_t, 8>;

    uint8_t state_byte(const HeapHeader &header)
    {
        return std::bit_cast<HeaderBytes>(header)[0];
    }

    void set_state_byte(HeapHeader &header, uint8_t state)
    {
        HeaderBytes bytes = std::bit_cast<HeaderBytes>(header);
        bytes[0] = state;
        std::memcpy(&header, bytes.data(), sizeof(header));
    }

    constexpr std::array generations{HeapGenerationState::Young,
                                     HeapGenerationState::Old,
                                     HeapGenerationState::OldRemembered};
}  // namespace

TEST(HeapObjectHeader, EightByteLayoutKeepsFloatPayloadAndStride)
{
    EXPECT_EQ(8u, sizeof(HeapObject));
    EXPECT_EQ(8u, alignof(HeapObject));
    EXPECT_EQ(8u, sizeof(HeapHeader));
    EXPECT_EQ(8u, alignof(HeapHeader));
    HeapHeader header(NativeLayoutId::TestOnly, 0x1234beef);
    HeaderBytes expected{0,    static_cast<uint8_t>(NativeLayoutId::TestOnly),
                         0x01, 0,
                         0xef, 0xbe,
                         0x34, 0x12};
    EXPECT_EQ(expected, std::bit_cast<HeaderBytes>(header));
    EXPECT_EQ(32u, sizeof(Float));
    EXPECT_EQ(24u, Float::value_offset());
    EXPECT_EQ(32u, (sizeof(Float) + value_ptr_granularity - 1) &
                       ~(value_ptr_granularity - 1));
}

TEST(HeapObjectHeader, ConstructorsInitializeGeneration)
{
    HeapObject bootstrap;
    EXPECT_FALSE(bootstrap.is_forwarded());
    EXPECT_FALSE(bootstrap.is_non_moving());
    EXPECT_EQ(0u, std::bit_cast<HeaderBytes>(bootstrap)[0]);
    EXPECT_EQ(HeapGenerationState::Young, bootstrap.generation_state());
    EXPECT_EQ(NativeLayoutId::Invalid, bootstrap.native_layout_id());
    EXPECT_EQ(0u, bootstrap.property_slot_count());

    HeapObject ordinary(NativeLayoutId::TestOnly, 0xabcd);
    EXPECT_FALSE(ordinary.is_forwarded());
    EXPECT_FALSE(ordinary.is_non_moving());
    EXPECT_EQ(0u, std::bit_cast<HeaderBytes>(ordinary)[0]);
    EXPECT_EQ(HeapGenerationState::Young, ordinary.generation_state());
    EXPECT_EQ(NativeLayoutId::TestOnly, ordinary.native_layout_id());
    EXPECT_EQ(0xabcdu, ordinary.property_slot_count());
}

TEST(HeapObjectHeader, GenerationUpdatesPreserveOtherState)
{
    for(HeapGenerationState generation: generations)
    {
        HeapHeader object(NativeLayoutId::TestOnly, 0x1234beef);
        set_state_byte(object, state_byte(object) | 0xe0);  // Spare bits 5–7.
        object.make_non_moving();
        object.set_generation(generation);

        for(HeapGenerationState next: generations)
        {
            auto expected = std::bit_cast<HeaderBytes>(object);
            expected[2] = static_cast<uint8_t>(next);
            object.set_generation(next);
            EXPECT_EQ(expected, std::bit_cast<HeaderBytes>(object));
            EXPECT_EQ(next, object.normal_generation());
            EXPECT_EQ(next, object.generation());
            EXPECT_FALSE(object.is_forwarded());
            EXPECT_TRUE(object.is_non_moving());
            EXPECT_EQ(0xe4u, state_byte(object));
        }
        EXPECT_EQ(NativeLayoutId::TestOnly, object.native_layout());
        EXPECT_EQ(0x1234beefu, object.property_slot_count());
    }
}

TEST(HeapObjectHeader, NonMovingMarkIsIdempotentAndPreservesNormalMetadata)
{
    for(HeapGenerationState generation: generations)
    {
        HeapHeader header(NativeLayoutId::TestOnly, 0x1234beef);
        header.set_generation(generation);
        set_state_byte(header, state_byte(header) | 0xe0);
        HeaderBytes expected = std::bit_cast<HeaderBytes>(header);
        expected[0] |= 0x04;
        header.make_non_moving();
        EXPECT_TRUE(header.is_non_moving());
        EXPECT_FALSE(header.is_forwarded());
        EXPECT_EQ(expected, std::bit_cast<HeaderBytes>(header));
        header.make_non_moving();
        EXPECT_EQ(expected, std::bit_cast<HeaderBytes>(header));
    }
}

TEST(HeapObjectHeader, ForwardedDiscriminatorUsesPointerTagsForAllStateBytes)
{
    size_t forwarded = 0;
    for(unsigned value = 0; value < 256; ++value)
    {
        HeapHeader object(NativeLayoutId::TestOnly);
        set_state_byte(object, static_cast<uint8_t>(value));
        // The discriminator is independent of generation validity. Generation
        // zero and malformed pointer tags remain invalid representations.
        EXPECT_EQ((value & value_ptr_mask) != 0, object.is_forwarded());
        forwarded += object.is_forwarded();
    }
    EXPECT_EQ(192u, forwarded);
}

TEST(HeapObjectHeader, ForwardingPreservesGenerationAndRecoversExactPointer)
{
    alignas(256) std::array<std::byte, 256> target_storage{};
    for(size_t offset = 0; offset < target_storage.size(); offset += 8)
    {
        // Synthetic aligned pointer values are never dereferenced.
        // Only VM-tagged targets are admissible. Exercise all tags and all
        // higher low-byte address bits, including bits 6--7.
        uintptr_t tag = offset & value_tag_mask;
        if(tag != value_collectible_ptr_tag && tag != value_immortal_ptr_tag &&
           tag != value_identity_ptr_tag)
        {
            continue;
        }
        auto *target =
            reinterpret_cast<HeapObject *>(target_storage.data() + offset);
        for(HeapGenerationState generation: generations)
        {
            HeapHeader source(NativeLayoutId::TestOnly, 0x1234beef);
            source.set_generation(generation);
            // Spare flags must not leak into the target.
            set_state_byte(source, state_byte(source) | 0xe0);
            source.install_forwarding_target(target);
            EXPECT_TRUE(source.is_forwarded());
            EXPECT_FALSE(source.is_non_moving());
            EXPECT_EQ(generation, source.generation());
            EXPECT_EQ(target, source.forwarding_target());
            uintptr_t stored;
            std::memcpy(&stored, &source, sizeof(stored));
            uintptr_t expected = reinterpret_cast<uintptr_t>(target) |
                                 static_cast<uintptr_t>(generation);
            EXPECT_EQ(expected, stored);
            EXPECT_EQ(static_cast<uint8_t>(expected), state_byte(source));
        }
    }
}

TEST(HeapObjectHeader, ObjectForwardingTouchesOnlyContainedHeader)
{
    struct Record : HeapObject
    {
        Record() : HeapObject(NativeLayoutId::TestOnly) {}
        uint64_t payload = 0x0123456789abcdef;
    };
    Record source;
    alignas(32) std::array<std::byte, 32 + sizeof(Record)> storage;
    Record *destination = std::construct_at(
        reinterpret_cast<Record *>(storage.data() + value_collectible_ptr_tag));
    destination->make_non_moving();
    destination->set_generation_state(HeapGenerationState::Old);
    source.set_generation_state(HeapGenerationState::Young);
    source.install_forwarding_target(destination);
    EXPECT_TRUE(source.is_forwarded());
    EXPECT_EQ(HeapGenerationState::Young, source.generation_state());
    EXPECT_FALSE(source.is_non_moving());
    EXPECT_EQ(destination, source.forwarding_target());
    EXPECT_EQ(uint64_t{0x0123456789abcdef}, source.payload);
    EXPECT_FALSE(destination->is_forwarded());
    EXPECT_TRUE(destination->is_non_moving());
    EXPECT_EQ(HeapGenerationState::Old, destination->generation_state());
    EXPECT_EQ(uint64_t{0x0123456789abcdef}, destination->payload);
    std::destroy_at(destination);
}

#ifndef NDEBUG
TEST(HeapObjectHeaderDeathTest, NormalOnlyAccessorsRejectForwardedHeaders)
{
    HeapHeader source(NativeLayoutId::TestOnly);
    alignas(32) std::array<std::byte, 32> storage;
    auto *destination = reinterpret_cast<HeapObject *>(
        storage.data() + value_collectible_ptr_tag);
    source.install_forwarding_target(destination);
    EXPECT_EQ(HeapGenerationState::Young, source.generation());
    EXPECT_FALSE(source.is_non_moving());
    EXPECT_EQ(destination, source.forwarding_target());
    EXPECT_DEATH((void)source.normal_generation(), "!is_forwarded");
    EXPECT_DEATH(source.make_non_moving(), "!is_forwarded");
    EXPECT_DEATH((void)source.native_layout(), "!is_forwarded");
    EXPECT_DEATH((void)source.property_slot_count(), "!is_forwarded");
    EXPECT_DEATH(source.set_property_slot_count(0), "!is_forwarded");
    EXPECT_DEATH(source.set_generation(HeapGenerationState::Young),
                 "!is_forwarded");
    EXPECT_DEATH(source.install_forwarding_target(destination),
                 "!is_forwarded");
}

TEST(HeapObjectHeaderDeathTest, InvalidGenerationIsRejectedInEitherForm)
{
    HeapHeader source(NativeLayoutId::TestOnly);
    for(uint8_t invalid: {uint8_t{0}, uint8_t{5}})
    {
        EXPECT_DEATH(
            source.set_generation(static_cast<HeapGenerationState>(invalid)),
            "valid_generation");
        auto bytes = std::bit_cast<HeaderBytes>(source);
        bytes[2] = invalid;
        std::memcpy(&source, bytes.data(), sizeof(source));
        EXPECT_DEATH((void)source.generation(), "valid_generation");
    }
    set_state_byte(source, 0x10);
    EXPECT_TRUE(source.is_forwarded());
    EXPECT_DEATH((void)source.generation(), "valid_generation");
}

TEST(HeapObjectHeaderDeathTest, ForwardingRequiresAMovableSourceAndTaggedTarget)
{
    HeapHeader source(NativeLayoutId::TestOnly);
    EXPECT_DEATH(source.install_forwarding_target(nullptr),
                 "target != nullptr");
    alignas(32) std::array<std::byte, 32> storage;
    for(size_t offset: {size_t{0}, size_t{17}, size_t{25}})
    {
        auto *invalid = reinterpret_cast<HeapObject *>(storage.data() + offset);
        EXPECT_DEATH(source.install_forwarding_target(invalid), "tag ==");
    }
    EXPECT_DEATH((void)source.forwarding_target(), "is_forwarded");
    source.make_non_moving();
    auto *valid = reinterpret_cast<HeapObject *>(storage.data() + 16);
    EXPECT_DEATH(source.install_forwarding_target(valid), "!is_non_moving");
}

TEST(HeapObjectHeaderDeathTest, ForwardingTargetRejectsMalformedPointerTags)
{
    HeapHeader source(NativeLayoutId::TestOnly);
    for(uint8_t state: {uint8_t{0x1d}, uint8_t{0x15}})
    {
        set_state_byte(source, state);
        EXPECT_TRUE(source.is_forwarded());
        EXPECT_DEATH((void)source.forwarding_target(), "tag ==");
    }
}
#endif
