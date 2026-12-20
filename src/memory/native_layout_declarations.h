#ifndef CL_NATIVE_LAYOUT_DECLARATIONS_H
#define CL_NATIVE_LAYOUT_DECLARATIONS_H

#include "memory/heap_reference_slot.h"

#include <cstddef>
#include <cstdint>

namespace cl
{
#define CL_OFFSETOF(type, member) offsetof(type, member)

    enum class ReferenceKind : uint8_t
    {
        Custom,
        StaticSpan,
        DynamicSmiSpan,
        DynamicPropertyCountSpan,
    };

    enum class ObjectSizeKind : uint8_t
    {
        Custom,
        StaticSize,
    };

    // Physical attribute-slot bounds, independent of GC reference-span counts.
    bool native_inline_slot_capacity_is_valid(NativeLayoutId layout,
                                              uint32_t capacity);

#define CL_DECLARE_EMPTY_VALUE_SPAN(type)                                      \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::StaticSpan;                                             \
    static constexpr uint64_t native_value_offset_in_words() { return 0; }     \
    static constexpr uint64_t native_static_reference_count() { return 0; }

#define CL_DECLARE_STATIC_VALUE_SPAN(type, first_value_member, count_expr)     \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::StaticSpan;                                             \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        static_assert(                                                         \
            CL_OFFSETOF(type, first_value_member) % sizeof(uint64_t) == 0,     \
            "Native value span must start on a word boundary");                \
        return CL_OFFSETOF(type, first_value_member) / sizeof(uint64_t);       \
    }                                                                          \
    static constexpr uint64_t native_static_reference_count()                  \
    {                                                                          \
        return count_expr;                                                     \
    }

#define CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(type, base_type, own_count_expr)  \
    static_assert(base_type::native_reference_kind ==                          \
                      ReferenceKind::StaticSpan,                               \
                  "Static inherited native value spans require a static "      \
                  "base span");                                                \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::StaticSpan;                                             \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        return base_type::native_value_offset_in_words();                      \
    }                                                                          \
    static constexpr uint64_t native_static_reference_count()                  \
    {                                                                          \
        return base_type::native_static_reference_count() + own_count_expr;    \
    }

#define CL_DECLARE_DYNAMIC_SMI_VALUE_SPAN(                                     \
    type, count_member, first_value_member, additional_reference_count_expr)   \
    CL_DECLARE_SCALED_SMI_VALUE_SPAN(type, count_member, first_value_member,   \
                                     additional_reference_count_expr, 1)

#define CL_DECLARE_SCALED_SMI_VALUE_SPAN(                                      \
    type, count_member, first_value_member, additional_reference_count_expr,   \
    multiplier)                                                                \
    static constexpr uint32_t native_count_multiplier = multiplier;            \
    static_assert(native_count_multiplier > 0);                                \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::DynamicSmiSpan;                                         \
    static constexpr uint32_t native_value_count_offset_in_words()             \
    {                                                                          \
        static_assert(CL_OFFSETOF(type, count_member) % sizeof(uint64_t) == 0, \
                      "Native dynamic value count must be word aligned");      \
        return CL_OFFSETOF(type, count_member) / sizeof(uint64_t);             \
    }                                                                          \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        static_assert(                                                         \
            CL_OFFSETOF(type, first_value_member) % sizeof(uint64_t) == 0,     \
            "Native value span must start on a word boundary");                \
        return CL_OFFSETOF(type, first_value_member) / sizeof(uint64_t);       \
    }                                                                          \
    static constexpr uint64_t native_additional_reference_count()              \
    {                                                                          \
        return additional_reference_count_expr;                                \
    }

#define CL_DECLARE_DYNAMIC_SMI_VALUE_SPAN_EXTENDS(                             \
    type, base_type, count_member, own_additional_reference_count_expr)        \
    static_assert(base_type::native_reference_kind ==                          \
                      ReferenceKind::StaticSpan,                               \
                  "Dynamic inherited native value spans require a static "     \
                  "base span");                                                \
    static constexpr uint32_t native_count_multiplier = 1;                     \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::DynamicSmiSpan;                                         \
    static constexpr uint32_t native_value_count_offset_in_words()             \
    {                                                                          \
        static_assert(CL_OFFSETOF(type, count_member) % sizeof(uint64_t) == 0, \
                      "Native dynamic value count must be word aligned");      \
        return CL_OFFSETOF(type, count_member) / sizeof(uint64_t);             \
    }                                                                          \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        return base_type::native_value_offset_in_words();                      \
    }                                                                          \
    static constexpr uint64_t native_additional_reference_count()              \
    {                                                                          \
        return base_type::native_static_reference_count() +                    \
               own_additional_reference_count_expr;                            \
    }

#define CL_DECLARE_DYNAMIC_PROPERTY_COUNT_VALUE_SPAN(                          \
    type, first_value_member, additional_reference_count_expr)                 \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::DynamicPropertyCountSpan;                               \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        static_assert(                                                         \
            CL_OFFSETOF(type, first_value_member) % sizeof(uint64_t) == 0,     \
            "Native value span must start on a word boundary");                \
        return CL_OFFSETOF(type, first_value_member) / sizeof(uint64_t);       \
    }                                                                          \
    static constexpr uint64_t native_additional_reference_count()              \
    {                                                                          \
        return additional_reference_count_expr;                                \
    }

#define CL_DECLARE_DYNAMIC_PROPERTY_COUNT_VALUE_SPAN_EXTENDS(                  \
    type, base_type, own_additional_reference_count_expr)                      \
    static_assert(base_type::native_reference_kind ==                          \
                      ReferenceKind::StaticSpan,                               \
                  "Dynamic inherited native value spans require a static "     \
                  "base span");                                                \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::DynamicPropertyCountSpan;                               \
    static constexpr uint64_t native_value_offset_in_words()                   \
    {                                                                          \
        return base_type::native_value_offset_in_words();                      \
    }                                                                          \
    static constexpr uint64_t native_additional_reference_count()              \
    {                                                                          \
        return base_type::native_static_reference_count() +                    \
               own_additional_reference_count_expr;                            \
    }

#define CL_DECLARE_CUSTOM_STRONG_SLOTS(type)                                   \
    static constexpr ReferenceKind native_reference_kind =                     \
        ReferenceKind::Custom;

#define CL_DECLARE_NATIVE_DESTROY(type, function)                              \
    static constexpr auto native_destroy = function;

#define CL_DECLARE_VISIT_WEAK_UNITS(type, function)                            \
    static constexpr auto native_visit_weak_units = function;

#define CL_DECLARE_STATIC_OBJECT_SIZE(type)                                    \
    static constexpr ObjectSizeKind native_object_size_kind =                  \
        ObjectSizeKind::StaticSize;                                            \
    static constexpr size_t native_static_object_size_in_bytes()               \
    {                                                                          \
        return sizeof(type);                                                   \
    }

#define CL_DECLARE_CUSTOM_OBJECT_SIZE(type, function)                          \
    static constexpr ObjectSizeKind native_object_size_kind =                  \
        ObjectSizeKind::Custom;                                                \
    static size_t native_object_size_in_bytes(const HeapObject *obj)           \
    {                                                                          \
        return function(static_cast<const type *>(obj));                       \
    }

    // Omit when the complete object extent is copied. This only describes a
    // byte-copy prefix; it does not establish relocation safety.
#define CL_DECLARE_CUSTOM_COPY_SIZE(type, function)                            \
    static size_t native_copy_size_in_bytes(const HeapObject *obj)             \
    {                                                                          \
        return function(static_cast<const type *>(obj));                       \
    }

}  // namespace cl

#endif  // CL_NATIVE_LAYOUT_DECLARATIONS_H
