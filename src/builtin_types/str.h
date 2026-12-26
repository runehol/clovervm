#ifndef CL_STRING_H
#define CL_STRING_H

#include "object_model/builtin_class_registry.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <assert.h>
#include <cstring>
#include <optional>
#include <stdint.h>
#include <string>
#include <string_view>
#include <wchar.h>

namespace cl
{
    typedef wchar_t cl_wchar;

    class ClassObject;
    class List;
    class ModuleObject;
    class Shape;
    class ThreadState;
    class Tuple;
    class VirtualMachine;
    struct NormalizedNonstridedSlice;
    struct NormalizedGeneralSlice;

    class String final : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout = NativeLayoutId::String;
        // Construction leaves only an old or null shape and no overflow.
        static constexpr bool may_initialize_young_references = false;

        String(ClassObject *cls, const cl_wchar *_data, TValue<SMI> _count)
            : Object(cls, native_layout), count(_count)
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], _data, n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(const cl_wchar *_data, TValue<SMI> _count)
            : Object(BootstrapObjectTag{}, native_layout), count(_count)
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], _data, n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(ClassObject *cls, const cl_wchar *_data)
            : Object(cls, native_layout),
              count(TValue<SMI>::from_smi(wcslen(_data)))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], _data, n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(const cl_wchar *_data)
            : Object(BootstrapObjectTag{}, native_layout),
              count(TValue<SMI>::from_smi(wcslen(_data)))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], _data, n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(ClassObject *cls, const std::wstring &str)
            : Object(cls, native_layout),
              count(TValue<SMI>::from_smi(str.size()))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], str.data(), n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(const std::wstring &str)
            : Object(BootstrapObjectTag{}, native_layout),
              count(TValue<SMI>::from_smi(str.size()))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], str.data(), n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(ClassObject *cls, std::wstring_view str)
            : Object(cls, native_layout),
              count(TValue<SMI>::from_smi(str.size()))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], str.data(), n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(std::wstring_view str)
            : Object(BootstrapObjectTag{}, native_layout),
              count(TValue<SMI>::from_smi(str.size()))
        {
            size_t n_chars = count.extract();
            memcpy(&this->data[0], str.data(), n_chars * sizeof(cl_wchar));
            this->data[n_chars] = 0;  // zero terminate for good measure
        }

        String(ClassObject *cls, TValue<SMI> _count)
            : Object(cls, native_layout), count(_count)
        {
            this->data[size_t(count.extract())] = 0;
        }

        void install_bootstrap_class(ThreadState *thread, ClassObject *new_cls);
        [[nodiscard]] Value char_at(ThreadState *thread, int64_t py_idx) const;
        [[nodiscard]] TValue<String>
        get_slice(ThreadState *thread,
                  const NormalizedNonstridedSlice &slice) const;
        [[nodiscard]] TValue<String>
        get_slice(ThreadState *thread,
                  const NormalizedGeneralSlice &slice) const;
        [[nodiscard]] TValue<String> concat(ThreadState *thread,
                                            const String *other) const;
        [[nodiscard]] TValue<String> capitalize(ThreadState *thread) const;
        [[nodiscard]] TValue<String> lower(ThreadState *thread) const;
        [[nodiscard]] TValue<String> swapcase(ThreadState *thread) const;
        [[nodiscard]] TValue<String> upper(ThreadState *thread) const;
        // Bounded searches require end <= length. A start greater than end
        // means no match; equal bounds form a valid empty search range.
        bool startswith(const String *prefix) const;
        bool startswith(const String *prefix, size_t start, size_t end) const;
        bool endswith(const String *suffix) const;
        bool endswith(const String *suffix, size_t start, size_t end) const;
        int64_t find(const String *needle) const;
        int64_t find(const String *needle, size_t start, size_t end) const;
        int64_t rfind(const String *needle) const;
        int64_t rfind(const String *needle, size_t start, size_t end) const;
        [[nodiscard]] Value index(ThreadState *thread,
                                  const String *needle) const;
        [[nodiscard]] Value index(ThreadState *thread, const String *needle,
                                  size_t start, size_t end) const;
        [[nodiscard]] Value rindex(ThreadState *thread,
                                   const String *needle) const;
        [[nodiscard]] Value rindex(ThreadState *thread, const String *needle,
                                   size_t start, size_t end) const;
        int64_t count_substring(const String *needle) const;
        int64_t count_substring(const String *needle, size_t start,
                                size_t end) const;
        [[nodiscard]] TValue<String> removeprefix(ThreadState *thread,
                                                  const String *prefix) const;
        [[nodiscard]] TValue<String> removesuffix(ThreadState *thread,
                                                  const String *suffix) const;
        [[nodiscard]] TValue<String> replace(ThreadState *thread,
                                             const String *old,
                                             const String *replacement,
                                             int64_t max_count = -1) const;
        [[nodiscard]] TValue<String> strip(ThreadState *thread) const;
        [[nodiscard]] TValue<String> strip(ThreadState *thread,
                                           const String *chars) const;
        [[nodiscard]] TValue<String> lstrip(ThreadState *thread) const;
        [[nodiscard]] TValue<String> lstrip(ThreadState *thread,
                                            const String *chars) const;
        [[nodiscard]] TValue<String> rstrip(ThreadState *thread) const;
        [[nodiscard]] TValue<String> rstrip(ThreadState *thread,
                                            const String *chars) const;
        bool isascii() const;
        bool isalpha() const;
        bool isdigit() const;
        bool isalnum() const;
        bool islower() const;
        bool isprintable() const;
        bool isspace() const;
        bool isupper() const;

        Member<TValue<SMI>> count;
        Member<Optional<TValue<SMI>>> cached_hash;
        cl_wchar data[1];

        static size_t allocation_size_for(const std::wstring &str)
        {
            return sizeof(String) + str.size() * sizeof(cl_wchar);
        }
        static size_t allocation_size_for(std::wstring_view str)
        {
            return sizeof(String) + str.size() * sizeof(cl_wchar);
        }
        static size_t allocation_size_for(const cl_wchar *str)
        {
            return sizeof(String) + wcslen(str) * sizeof(cl_wchar);
        }
        static size_t allocation_size_for(size_t n_chars)
        {
            return sizeof(String) + n_chars * sizeof(cl_wchar);
        }
        static size_t allocation_size_for(TValue<SMI> count)
        {
            return allocation_size_for(size_t(count.extract()));
        }
        static size_t allocation_size_for(ClassObject *, TValue<SMI> count)
        {
            return allocation_size_for(count);
        }
        static size_t allocation_size_for(ClassObject *, const cl_wchar *str)
        {
            return allocation_size_for(str);
        }
        static size_t allocation_size_for(ClassObject *,
                                          const std::wstring &str)
        {
            return allocation_size_for(str);
        }
        static size_t allocation_size_for(ClassObject *, std::wstring_view str)
        {
            return allocation_size_for(str);
        }
        static size_t object_size_in_bytes(const String *str)
        {
            return allocation_size_for(size_t(str->count.extract()));
        }

        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(String, Object, 2);
        CL_DECLARE_CUSTOM_OBJECT_SIZE(String, String::object_size_in_bytes);
    };

    static inline bool operator==(const String &a, const std::wstring &b)
    {
        return a.data == b;
    }

    static inline bool operator==(const std::wstring &a, const String &b)
    {
        return a == b.data;
    }

    // Unlike has_native_layout<String>, this excludes string subclasses.
    bool is_exact_string(ThreadState *thread, Value value);
    TValue<String> string_repr(ThreadState *thread, TValue<String> string);

    TValue<String> exact_string_from_contents(ThreadState *thread,
                                              TValue<String> text);
    uint64_t string_hash(TValue<String> s);
    NOINLINE TValue<SMI> string_hash_normalized_slow(TValue<String> s);
    ALWAYSINLINE TValue<SMI> string_hash_normalized(TValue<String> s)
    {
        auto cached = s.extract()->cached_hash.value();
        if(likely(cached.has_value()))
        {
            return cached.value();
        }
        return string_hash_normalized_slow(s);
    }
    bool string_eq_slow_path(TValue<String> a, TValue<String> b);
    int string_compare(TValue<String> a, TValue<String> b);
    const cl_wchar *string_as_wchar_t(TValue<String> s);
    std::wstring_view string_view(TValue<String> s);
    std::optional<TValue<String>>
    try_make_string_from_utf8(ThreadState *thread, std::string_view bytes);
    BuiltinClassDefinition make_str_class(VirtualMachine *vm);
    void install_str_class_methods(VirtualMachine *vm);
    void install_str_helpers(VirtualMachine *vm, ModuleObject *module);
    void install_str_python_methods(VirtualMachine *vm, ModuleObject *module);

    static inline bool string_eq(TValue<String> a, TValue<String> b)
    {
        {
            // pointer equality -> true
            if(a.raw_value().as.integer == b.raw_value().as.integer)
            {
                return true;
            }

            // if both are interned, that's good enough
            if((a.raw_value().as.integer & b.raw_value().as.integer) &
               value_immortal_ptr_tag)
            {
                return false;
            }

            // otherwise compare the strings byte per byte
            return string_eq_slow_path(a, b);
        }
    }

    static_assert(std::is_trivially_destructible_v<String>);
}  // namespace cl

#endif  // CL_STRING_H
