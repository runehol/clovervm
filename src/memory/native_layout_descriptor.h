#ifndef CL_NATIVE_LAYOUT_DESCRIPTOR_H
#define CL_NATIVE_LAYOUT_DESCRIPTOR_H

#include "bytecode/code_object_strong_slots.h"
#include "memory/heap_reference_slot.h"
#include "memory/native_layout_declarations.h"
#include "memory/native_layout_id.h"
#include "memory/native_layout_registry.h"
#include "memory/native_layout_types.h"
#include "object_model/heap_object.h"
#include "object_model/value.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <type_traits>

namespace cl
{
    class VirtualMachine;

    struct ReferenceDescriptor
    {
        ReferenceKind kind;
        bool has_custom_strong_slots;
        uint16_t count_offset_words;
        uint32_t static_reference_count;
        uint64_t value_offset_words;
        uint32_t additional_reference_count;
        uint32_t count_multiplier;
        void (*visit_weak_units)(HeapObject *, WeakUnitVisitor);

        static constexpr ReferenceDescriptor
        static_span(uint64_t value_offset_words, uint32_t reference_count)
        {
            return ReferenceDescriptor{
                ReferenceKind::StaticSpan, false, 0, reference_count,
                value_offset_words,        0,     1, nullptr};
        }

        static constexpr ReferenceDescriptor dynamic_smi_span(
            uint16_t count_offset_words, uint64_t value_offset_words,
            uint32_t additional_reference_count, uint32_t count_multiplier = 1)
        {
            return ReferenceDescriptor{ReferenceKind::DynamicSmiSpan,
                                       false,
                                       count_offset_words,
                                       0,
                                       value_offset_words,
                                       additional_reference_count,
                                       count_multiplier,
                                       nullptr};
        }

        static constexpr ReferenceDescriptor
        dynamic_property_count_span(uint64_t value_offset_words,
                                    uint32_t additional_reference_count)
        {
            return ReferenceDescriptor{ReferenceKind::DynamicPropertyCountSpan,
                                       false,
                                       0,
                                       0,
                                       value_offset_words,
                                       additional_reference_count,
                                       1,
                                       nullptr};
        }

        static constexpr ReferenceDescriptor custom()
        {
            return ReferenceDescriptor{
                ReferenceKind::Custom, false, 0, 0, 0, 0, 1, nullptr};
        }
    };

    static_assert(sizeof(ReferenceDescriptor) == 32);

    struct OrdinaryReferenceSpan
    {
        uint64_t value_offset_words;
        uint64_t value_count;
    };

    // The supplied object and span storage must remain valid throughout the
    // visit. Every initialized cell is visited, including immediates and nulls.
    template <typename Visitor>
    void visit_ordinary_reference_slots(HeapObject *object,
                                        OrdinaryReferenceSpan span,
                                        Visitor &&visitor)
    {
        assert(object != nullptr);
        std::byte *address = reinterpret_cast<std::byte *>(object) +
                             span.value_offset_words * sizeof(uint64_t);
        for(uint64_t idx = 0; idx < span.value_count; ++idx)
        {
            std::invoke(visitor, HeapReferenceSlot(address));
            address += sizeof(uint64_t);
        }
    }

    // Resolves one contiguous in-object span without reading its reference
    // cells. Custom handling is unsupported, distinct from a supported empty
    // span.
    inline std::optional<OrdinaryReferenceSpan>
    resolve_ordinary_reference_span(const HeapObject *object,
                                    const ReferenceDescriptor &descriptor)
    {
        assert(object != nullptr);
        switch(descriptor.kind)
        {
            case ReferenceKind::StaticSpan:
                return OrdinaryReferenceSpan{descriptor.value_offset_words,
                                             descriptor.static_reference_count};
            case ReferenceKind::DynamicSmiSpan:
                {
                    Value count_value =
                        *(reinterpret_cast<const Value *>(object) +
                          descriptor.count_offset_words);
                    assert(count_value.is_smi());
                    int64_t dynamic_count = count_value.get_smi();
                    assert(dynamic_count >= 0);
                    return OrdinaryReferenceSpan{
                        descriptor.value_offset_words,
                        static_cast<uint64_t>(dynamic_count) *
                                descriptor.count_multiplier +
                            descriptor.additional_reference_count};
                }
            case ReferenceKind::DynamicPropertyCountSpan:
                return OrdinaryReferenceSpan{
                    descriptor.value_offset_words,
                    static_cast<uint64_t>(object->property_slot_count()) +
                        descriptor.additional_reference_count};
            case ReferenceKind::Custom:
                return std::nullopt;
        }
        assert(false && "invalid reference descriptor kind");
        __builtin_unreachable();
    }

    struct ObjectSizeDescriptor
    {
        ObjectSizeKind kind;
        size_t static_size_in_bytes;
        size_t (*custom_size_in_bytes)(const HeapObject *);

        static constexpr ObjectSizeDescriptor static_size(size_t size_in_bytes)
        {
            return ObjectSizeDescriptor{ObjectSizeKind::StaticSize,
                                        size_in_bytes, nullptr};
        }

        static constexpr ObjectSizeDescriptor
        custom(size_t (*custom_size_in_bytes)(const HeapObject *))
        {
            return ObjectSizeDescriptor{ObjectSizeKind::Custom, 0,
                                        custom_size_in_bytes};
        }
    };

    struct NativeLayoutDescriptor
    {
        ReferenceDescriptor references;
        ObjectSizeDescriptor object_size;
        // Null means preserve the complete object extent as opaque bytes.
        size_t (*custom_copy_size_in_bytes)(const HeapObject *);
        void (*destroy)(VirtualMachine *, HeapObject *);
    };

    static_assert(sizeof(NativeLayoutDescriptor) ==
                  sizeof(ReferenceDescriptor) + sizeof(ObjectSizeDescriptor) +
                      sizeof(size_t (*)(const HeapObject *)) +
                      sizeof(void (*)(HeapObject *)));

    struct NativeLayoutInfo
    {
        size_t allocated_size;
        size_t copy_size;
        // Absent for custom-only scanning, distinct from a supported empty
        // span. Supplemental custom scanners remain independent of this span.
        std::optional<OrdinaryReferenceSpan> strong_span;
    };

    constexpr size_t native_layout_descriptor_count()
    {
        return static_cast<size_t>(NativeLayoutId::Count);
    }

    namespace native_layout_descriptor_detail
    {
        template <NativeLayoutId native_layout> struct NativeLayoutTraits;

        template <typename T>
        constexpr bool has_custom_strong_slots =
            requires(T &object, void (*visit)(HeapReferenceSlot)) {
                object.visit_custom_strong_slots(visit);
            };

        template <typename T, typename Visitor>
        void visit_custom_strong_slots(HeapObject *object, Visitor &visitor)
        {
            if constexpr(has_custom_strong_slots<T>)
            {
                static_cast<T *>(object)->visit_custom_strong_slots(visitor);
            }
        }

        template <typename T> struct NativeLayoutReferenceDescriptorBuilder
        {
            static constexpr ReferenceDescriptor build()
            {
                ReferenceDescriptor descriptor = build_references();
                descriptor.has_custom_strong_slots = has_custom_strong_slots<T>;
                if constexpr(requires { T::native_visit_weak_units; })
                {
                    descriptor.visit_weak_units = T::native_visit_weak_units;
                }
                return descriptor;
            }

        private:
            static constexpr ReferenceDescriptor build_references()
            {
                if constexpr(T::native_reference_kind ==
                             ReferenceKind::StaticSpan)
                {
                    return ReferenceDescriptor::static_span(
                        T::native_value_offset_in_words(),
                        T::native_static_reference_count());
                }
                else if constexpr(T::native_reference_kind ==
                                  ReferenceKind::DynamicSmiSpan)
                {
                    return ReferenceDescriptor::dynamic_smi_span(
                        T::native_value_count_offset_in_words(),
                        T::native_value_offset_in_words(),
                        T::native_additional_reference_count(),
                        T::native_count_multiplier);
                }
                else if constexpr(T::native_reference_kind ==
                                  ReferenceKind::DynamicPropertyCountSpan)
                {
                    return ReferenceDescriptor::dynamic_property_count_span(
                        T::native_value_offset_in_words(),
                        T::native_additional_reference_count());
                }
                else
                {
                    return ReferenceDescriptor::custom();
                }
            }
        };

        template <typename T> struct NativeLayoutObjectSizeDescriptorBuilder
        {
            static constexpr ObjectSizeDescriptor build()
            {
                if constexpr(T::native_object_size_kind ==
                             ObjectSizeKind::StaticSize)
                {
                    return ObjectSizeDescriptor::static_size(
                        T::native_static_object_size_in_bytes());
                }
                else
                {
                    return ObjectSizeDescriptor::custom(
                        T::native_object_size_in_bytes);
                }
            }
        };

        template <typename T>
        constexpr auto native_copy_size_function()
            -> size_t (*)(const HeapObject *)
        {
            if constexpr(requires { T::native_copy_size_in_bytes; })
            {
                return T::native_copy_size_in_bytes;
            }
            else
            {
                return nullptr;
            }
        }

        template <typename T>
        constexpr auto native_destroy_function()
            -> void (*)(VirtualMachine *, HeapObject *)
        {
            if constexpr(requires { T::native_destroy; })
            {
                return T::native_destroy;
            }
            return nullptr;
        }

#define CL_DECLARE_NATIVE_LAYOUT(type)                                         \
    template <> struct NativeLayoutTraits<type::native_layout>                 \
    {                                                                          \
        using object_type = type;                                              \
        static constexpr NativeLayoutId native_layout = type::native_layout;   \
        static constexpr const char *cpp_name = #type;                         \
        static_assert(type::mobility == Mobility::Stable ||                    \
                          (std::is_trivially_copyable_v<type> &&               \
                           std::is_trivially_destructible_v<type> &&           \
                           native_destroy_function<type>() == nullptr),        \
                      #type " cannot be evacuated by byte copy");              \
        static constexpr NativeLayoutDescriptor descriptor = {                 \
            NativeLayoutReferenceDescriptorBuilder<type>::build(),             \
            NativeLayoutObjectSizeDescriptorBuilder<type>::build(),            \
            native_copy_size_function<type>(),                                 \
            native_destroy_function<type>()};                                  \
    }

        CL_NATIVE_LAYOUT_REGISTRY(CL_DECLARE_NATIVE_LAYOUT);

        constexpr size_t native_layout_index(NativeLayoutId native_layout)
        {
            return static_cast<size_t>(native_layout);
        }

        constexpr bool
        reference_descriptor_is_valid(const ReferenceDescriptor &descriptor)
        {
            switch(descriptor.kind)
            {
                case ReferenceKind::Custom:
                    return descriptor.has_custom_strong_slots;
                case ReferenceKind::DynamicSmiSpan:
                    return descriptor.count_multiplier != 0;
                case ReferenceKind::StaticSpan:
                case ReferenceKind::DynamicPropertyCountSpan:
                    return true;
            }
            return false;
        }

        constexpr bool
        object_size_descriptor_is_valid(const ObjectSizeDescriptor &descriptor)
        {
            switch(descriptor.kind)
            {
                case ObjectSizeKind::Custom:
                    return descriptor.custom_size_in_bytes != nullptr;
                case ObjectSizeKind::StaticSize:
                    return true;
            }
            return false;
        }

        constexpr bool native_layout_descriptor_is_valid(
            const NativeLayoutDescriptor &descriptor)
        {
            return reference_descriptor_is_valid(descriptor.references) &&
                   object_size_descriptor_is_valid(descriptor.object_size);
        }

        constexpr bool native_layout_descriptor_table_is_complete(
            const std::array<NativeLayoutDescriptor,
                             native_layout_descriptor_count()> &descriptors)
        {
            for(size_t idx = native_layout_index(NativeLayoutId::Invalid) + 1;
                idx < native_layout_descriptor_count(); ++idx)
            {
                if(idx == native_layout_index(NativeLayoutId::TestOnly))
                {
                    continue;
                }
                if(!native_layout_descriptor_is_valid(descriptors[idx]))
                {
                    return false;
                }
            }
            return true;
        }

        constexpr std::array<NativeLayoutDescriptor,
                             native_layout_descriptor_count()>
        make_native_layout_descriptors()
        {
            std::array<NativeLayoutDescriptor, native_layout_descriptor_count()>
                descriptors{};

#define CL_SET_NATIVE_LAYOUT_DESCRIPTOR(type)                                  \
    descriptors[native_layout_index(type::native_layout)] =                    \
        NativeLayoutTraits<type::native_layout>::descriptor
            CL_NATIVE_LAYOUT_REGISTRY(CL_SET_NATIVE_LAYOUT_DESCRIPTOR);
#undef CL_SET_NATIVE_LAYOUT_DESCRIPTOR

            return descriptors;
        }

        inline constexpr std::array native_layout_descriptors =
            make_native_layout_descriptors();
        static_assert(
            native_layout_descriptor_table_is_complete(
                native_layout_descriptors),
            "Every native layout ID must support references, strong slot "
            "enumeration and object-size queries");
    }  // namespace native_layout_descriptor_detail

    inline const NativeLayoutDescriptor &
    native_layout_descriptor_for(NativeLayoutId native_layout)
    {
        assert(native_layout != NativeLayoutId::Invalid);
        assert(native_layout_descriptor_detail::native_layout_index(
                   native_layout) < native_layout_descriptor_count());
        const NativeLayoutDescriptor &descriptor =
            native_layout_descriptor_detail::native_layout_descriptors
                [native_layout_descriptor_detail::native_layout_index(
                    native_layout)];
        assert(
            native_layout_descriptor_detail::native_layout_descriptor_is_valid(
                descriptor));
        return descriptor;
    }

    size_t object_size_in_bytes(const HeapObject *obj);

    // Queries live layout state without reading payload cells. Copy size is a
    // byte-preservation bound, not movement admission or a constructed-element
    // count. Allocation size excludes allocator rounding.
    NativeLayoutInfo native_layout_info(const HeapObject *obj);

    // Synchronously visits this object's own strong cells. Ordinary spans and
    // supplemental custom scanning can coexist. Slot storage must remain valid
    // throughout the visit, with no managed allocation, safepoints, or reentry.
    template <typename Visitor>
    void visit_strong_reference_slots(HeapObject *object, Visitor &&visitor)
    {
        assert(object != nullptr);
        NativeLayoutId layout = object->native_layout_id();
        const ReferenceDescriptor &descriptor =
            native_layout_descriptor_for(layout).references;
        auto span = resolve_ordinary_reference_span(object, descriptor);
        assert(span.has_value() || descriptor.has_custom_strong_slots);
        if(span)
        {
            visit_ordinary_reference_slots(object, *span, visitor);
        }
        if(descriptor.has_custom_strong_slots)
        {
            switch(layout)
            {
#define CL_VISIT_CUSTOM_STRONG_SLOTS(type)                                     \
    case type::native_layout:                                                  \
        return native_layout_descriptor_detail::visit_custom_strong_slots<     \
            type>(object, visitor)
                CL_NATIVE_LAYOUT_REGISTRY(CL_VISIT_CUSTOM_STRONG_SLOTS);
#undef CL_VISIT_CUSTOM_STRONG_SLOTS
                default:
                    assert(false && "custom scanner layout is unregistered");
                    __builtin_unreachable();
            }
        }
    }

    // Enumerates exact repair units, not entire owners for late rescanning.
    // Repair may run during scanning or after strong closure. Callbacks must
    // not trigger reclamation, Python execution or a safepoint.
    void visit_weak_reference_units(HeapObject *object,
                                    WeakUnitVisitor visitor);

}  // namespace cl

#endif  // CL_NATIVE_LAYOUT_DESCRIPTOR_H
