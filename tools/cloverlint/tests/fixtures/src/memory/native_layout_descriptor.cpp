#include <cstdint>

namespace cl
{
    struct Value
    {
        uint64_t bits;
    };
    struct SMI;
    struct Target;
    template <typename T> struct TValue
    {
        Value value;
    };
    template <typename T> struct Optional
    {
        T value;
    };
    template <typename T> struct Member
    {
        T value;
    };
    template <typename T> struct MemberHeapPtr
    {
        T *value;
    };

    struct Prefix
    {
        uint64_t native_data;
    };
    struct Base
    {
        MemberHeapPtr<Target> inherited;
    };
    struct Good : Prefix, Base
    {
        using Reference = Member<Optional<TValue<Target>>>;
        Reference present;
        Member<TValue<SMI>> immediate;
    };
    struct Short : Base
    {
        Member<Optional<TValue<Target>>> missing;
    };
    struct Late : Prefix, Base
    {
        Member<Value> covered;
    };
    struct Empty
    {
        Member<Value> missing;
    };
    struct Excluded
    {
        Member<Value> custom_or_dynamic;
    };
    struct Unregistered
    {
        Member<Value> missing;
    };

    enum class ReferenceKind
    {
        Custom,
        StaticSpan,
        DynamicSmiSpan,
    };
    struct ReferenceDescriptor
    {
        ReferenceKind kind;
        uint64_t value_offset_words;
        uint32_t static_reference_count;
        bool has_custom_strong_slots;
        void (*visit_weak_units)();
    };
    struct NativeLayoutDescriptor
    {
        ReferenceDescriptor references;
    };

    namespace native_layout_descriptor_detail
    {
        template <unsigned Layout> struct NativeLayoutTraits;

        constexpr NativeLayoutDescriptor span(uint64_t start, uint32_t count)
        {
            return {{ReferenceKind::StaticSpan, start, count, false, nullptr}};
        }

        template <> struct NativeLayoutTraits<1>
        {
            using object_type = Good;
            static constexpr auto descriptor = span(1, 2);
        };
        template <> struct NativeLayoutTraits<2>
        {
            using object_type = Short;
            static constexpr auto descriptor = span(0, 1);
        };
        template <> struct NativeLayoutTraits<3>
        {
            using object_type = Late;
            static constexpr auto descriptor = span(2, 1);
        };
        template <> struct NativeLayoutTraits<4>
        {
            using object_type = Empty;
            static constexpr auto descriptor = span(0, 0);
        };
        template <> struct NativeLayoutTraits<5>
        {
            using object_type = Excluded;
            static constexpr NativeLayoutDescriptor descriptor{
                {ReferenceKind::DynamicSmiSpan, 0, 0, false, nullptr}};
        };
        template <> struct NativeLayoutTraits<6>
        {
            using object_type = Excluded;
            static constexpr NativeLayoutDescriptor descriptor{
                {ReferenceKind::StaticSpan, 0, 0, true, nullptr}};
        };
        void visit_weak();
        template <> struct NativeLayoutTraits<7>
        {
            using object_type = Excluded;
            static constexpr NativeLayoutDescriptor descriptor{
                {ReferenceKind::StaticSpan, 0, 0, false, visit_weak}};
        };
    }  // namespace native_layout_descriptor_detail
}  // namespace cl
