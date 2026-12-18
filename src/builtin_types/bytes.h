#ifndef CL_BYTES_H
#define CL_BYTES_H

#include "object_model/builtin_class_registry.h"
#include "object_model/member.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace cl
{
    class ClassObject;
    class List;
    class ModuleObject;
    class String;
    class ThreadState;
    class Tuple;
    class VirtualMachine;
    struct NormalizedNonstridedSlice;
    struct NormalizedGeneralSlice;

    class Bytes : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout = NativeLayoutId::Bytes;

        Bytes(ClassObject *cls, std::span<const uint8_t> bytes)
            : Object(cls, native_layout),
              count(TValue<SMI>::from_smi(static_cast<int64_t>(bytes.size())))
        {
            copy_bytes(bytes);
        }

        explicit Bytes(ClassObject *cls, TValue<SMI> _count)
            : Object(cls, native_layout), count(_count)
        {
        }

        [[nodiscard]] Value byte_at(ThreadState *thread, int64_t py_idx) const;
        [[nodiscard]] TValue<Bytes>
        get_slice(ThreadState *thread,
                  const NormalizedNonstridedSlice &slice) const;
        [[nodiscard]] TValue<Bytes>
        get_slice(ThreadState *thread,
                  const NormalizedGeneralSlice &slice) const;
        [[nodiscard]] TValue<Bytes> concat(ThreadState *thread,
                                           const Bytes *other) const;
        // Bounded searches require end <= length. A start greater than end
        // means no match; equal bounds form a valid empty search range.
        bool startswith(const Bytes *prefix) const;
        bool startswith(const Bytes *prefix, size_t start, size_t end) const;
        bool endswith(const Bytes *suffix) const;
        bool endswith(const Bytes *suffix, size_t start, size_t end) const;
        int64_t find(const Bytes *needle) const;
        int64_t find(const Bytes *needle, size_t start, size_t end) const;
        int64_t find_byte(uint8_t needle) const;
        int64_t find_byte(uint8_t needle, size_t start, size_t end) const;
        int64_t rfind(const Bytes *needle) const;
        int64_t rfind(const Bytes *needle, size_t start, size_t end) const;
        int64_t rfind_byte(uint8_t needle) const;
        int64_t rfind_byte(uint8_t needle, size_t start, size_t end) const;
        [[nodiscard]] Value index(ThreadState *thread,
                                  const Bytes *needle) const;
        [[nodiscard]] Value index(ThreadState *thread, const Bytes *needle,
                                  size_t start, size_t end) const;
        [[nodiscard]] Value index_byte(ThreadState *thread,
                                       uint8_t needle) const;
        [[nodiscard]] Value index_byte(ThreadState *thread, uint8_t needle,
                                       size_t start, size_t end) const;
        [[nodiscard]] Value rindex(ThreadState *thread,
                                   const Bytes *needle) const;
        [[nodiscard]] Value rindex(ThreadState *thread, const Bytes *needle,
                                   size_t start, size_t end) const;
        [[nodiscard]] Value rindex_byte(ThreadState *thread,
                                        uint8_t needle) const;
        [[nodiscard]] Value rindex_byte(ThreadState *thread, uint8_t needle,
                                        size_t start, size_t end) const;
        int64_t count_subsequence(const Bytes *needle) const;
        int64_t count_subsequence(const Bytes *needle, size_t start,
                                  size_t end) const;
        int64_t count_byte(uint8_t needle) const;
        int64_t count_byte(uint8_t needle, size_t start, size_t end) const;
        bool contains_byte(uint8_t needle) const;
        [[nodiscard]] TValue<Bytes> removeprefix(ThreadState *thread,
                                                 const Bytes *prefix) const;
        [[nodiscard]] TValue<Bytes> removesuffix(ThreadState *thread,
                                                 const Bytes *suffix) const;
        [[nodiscard]] TValue<Bytes> replace(ThreadState *thread,
                                            const Bytes *old,
                                            const Bytes *replacement,
                                            int64_t max_count = -1) const;

        Member<TValue<SMI>> count;
        uint8_t data[1];

        static size_t allocation_size_for(ClassObject *,
                                          std::span<const uint8_t> bytes)
        {
            return storage_size_for(bytes.size());
        }
        static size_t allocation_size_for(ClassObject *, TValue<SMI> count)
        {
            return storage_size_for(size_t(count.extract()));
        }
        static size_t object_size_in_bytes(const Bytes *bytes)
        {
            return storage_size_for(size_t(bytes->count.extract()));
        }

        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(Bytes, Object, 1);
        CL_DECLARE_CUSTOM_OBJECT_SIZE(Bytes, Bytes::object_size_in_bytes);

    private:
        static size_t storage_count_for(size_t n_bytes)
        {
            return n_bytes == 0 ? 1 : n_bytes;
        }
        static size_t storage_size_for(size_t n_bytes)
        {
            return sizeof(Bytes) + (storage_count_for(n_bytes) - 1);
        }
        void copy_bytes(std::span<const uint8_t> bytes)
        {
            for(size_t idx = 0; idx < bytes.size(); ++idx)
            {
                data[idx] = bytes[idx];
            }
        }
    };

    class BytesIterator : public Object
    {
    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::BytesIterator;
        BytesIterator(ClassObject *cls, TValue<Bytes> source)
            : Object(cls, native_layout),
              source(Optional<TValue<Bytes>>::some(source)),
              index(TValue<SMI>::from_smi(0))
        {
        }

        Member<Optional<TValue<Bytes>>> source;
        Member<TValue<SMI>> index;
        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(BytesIterator, Object, 2);
        CL_DECLARE_STATIC_OBJECT_SIZE(BytesIterator);
    };

    static_assert(std::is_trivially_destructible_v<BytesIterator>);
    BuiltinClassDefinition make_bytes_iterator_class(VirtualMachine *vm);

    std::span<const uint8_t> bytes_view(TValue<Bytes> value);
    uint64_t bytes_hash(TValue<Bytes> value);
    TValue<SMI> bytes_hash_normalized(TValue<Bytes> value);
    bool bytes_eq(TValue<Bytes> left, TValue<Bytes> right);
    int bytes_compare(TValue<Bytes> left, TValue<Bytes> right);
    TValue<String> bytes_repr(ThreadState *thread, TValue<Bytes> value);
    BuiltinClassDefinition make_bytes_class(VirtualMachine *vm);
    void install_bytes_class_methods(VirtualMachine *vm);
    void install_bytes_helpers(VirtualMachine *vm, ModuleObject *module);
    void install_bytes_python_methods(VirtualMachine *vm, ModuleObject *module);

}  // namespace cl

#endif  // CL_BYTES_H
