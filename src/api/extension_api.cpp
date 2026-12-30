#include "api/extension_handle.h"
#include "object_model/identity.h"

#include "builtin_types/bigint.h"
#include "builtin_types/bytearray.h"
#include "builtin_types/bytes.h"
#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/int.h"
#include "builtin_types/list.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "builtin_types/unicode.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/typed_value.h"
#include "runtime/os_error.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace cl
{
    namespace
    {
        clover_status set_extension_api_error(clover_context *ctx,
                                              const wchar_t *type_name,
                                              const wchar_t *message)
        {
            (void)ctx->thread->set_pending_builtin_exception_string(type_name,
                                                                    message);
            return CLOVER_STATUS_ERROR;
        }

        bool unwrap_extension_value(clover_context *ctx, clover_handle handle,
                                    Value &out)
        {
            out = resolve_handle(handle);
            if(!out.is_vm_sentinel())
            {
                return true;
            }
            if(!ctx->thread->has_pending_exception())
            {
                (void)set_extension_api_error(
                    ctx, L"TypeError",
                    L"native extension value handle is invalid");
            }
            return false;
        }

        [[nodiscard]] Expected<Value> unwrap_byteslike(clover_context *ctx,
                                                       clover_handle handle)
        {
            if(handle == 0)
            {
                return Expected<Value>::raise_exception(
                    ctx->thread, L"TypeError",
                    L"native extension value handle is null");
            }
            Value value;
            if(!unwrap_extension_value(ctx, handle, value))
            {
                return Expected<Value>::propagate_exception(ctx->thread);
            }
            if(!has_native_layout<Bytes>(value) &&
               !has_native_layout<ByteArray>(value))
            {
                return Expected<Value>::raise_exception(
                    ctx->thread, L"TypeError",
                    L"a bytes-like object is required");
            }
            return Expected<Value>::ok(value);
        }

        Dict *unwrap_dict(clover_context *ctx, clover_handle handle)
        {
            Value value;
            if(!unwrap_extension_value(ctx, handle, value))
            {
                return nullptr;
            }
            if(!has_native_layout<Dict>(value))
            {
                (void)set_extension_api_error(
                    ctx, L"TypeError", L"value cannot be converted to dict");
                return nullptr;
            }
            return value.get_ptr<Dict>();
        }

        bool can_use_string_keyed_dict(ThreadState *thread, const Dict *dict,
                                       Value key)
        {
            return dict->get_shape() ==
                       thread->get_exact_dict_string_key_shape() &&
                   is_exact_string(thread, key);
        }

        TValue<Function> builtin_dict_method(ThreadState *thread,
                                             const wchar_t *name)
        {
            VirtualMachine *vm = thread->get_machine();
            return TValue<Function>::from_value_assumed(
                vm->dict_class()->get_own_property(
                    vm->get_or_create_interned_string_value(name)));
        }

        std::optional<TValue<String>>
        decode_dict_string_key(clover_context *ctx, const char *key)
        {
            if(key == nullptr)
            {
                (void)set_extension_api_error(
                    ctx, L"ValueError",
                    L"native extension dict key must not be null");
                return std::nullopt;
            }
            std::optional<TValue<String>> string =
                try_make_string_from_utf8(ctx->thread, std::string_view(key));
            if(!string.has_value())
            {
                (void)set_extension_api_error(
                    ctx, L"ValueError",
                    L"native extension dict key must be valid UTF-8");
                return std::nullopt;
            }
            return string;
        }

        void initialize_item_outputs(clover_context *ctx, bool *found,
                                     clover_handle *out_value)
        {
            if(found != nullptr)
            {
                *found = false;
            }
            if(out_value != nullptr)
            {
                *out_value = allocate_handle(ctx, Value::None());
            }
        }

        enum class DictSnapshotKind
        {
            Keys,
            Values,
            Items,
        };

        clover_handle dict_snapshot(clover_context *ctx, clover_handle handle,
                                    DictSnapshotKind kind)
        {
            Dict *dict = unwrap_dict(ctx, handle);
            if(dict == nullptr)
            {
                return clover_propagate_error(ctx);
            }

            StackRoot<TValue<List>> result(
                ctx->thread, ctx->thread->make_object_value<List>());
            result.extract()->reserve(ctx->thread, dict->size());
            for(Dict::EntryView entry: *dict)
            {
                if(kind == DictSnapshotKind::Keys)
                {
                    result.extract()->append(ctx->thread, entry.key);
                }
                else if(kind == DictSnapshotKind::Values)
                {
                    result.extract()->append(ctx->thread, entry.value);
                }
                else
                {
                    TValue<Tuple> item =
                        ctx->thread->make_object_value<Tuple>(2);
                    item.extract()->initialize_item_unchecked(ctx->thread, 0,
                                                              entry.key);
                    item.extract()->initialize_item_unchecked(ctx->thread, 1,
                                                              entry.value);
                    result.extract()->append(ctx->thread, item.raw_value());
                }
            }
            return allocate_handle(ctx, result.raw_value());
        }
    }  // namespace
}  // namespace cl

extern "C" CL_EXPORT clover_handle clover_none(clover_context *ctx)
{
    return cl::allocate_handle(ctx, cl::Value::None());
}

extern "C" CL_EXPORT clover_handle clover_bool_from_bool(clover_context *ctx,
                                                         bool value)
{
    return cl::allocate_handle(ctx,
                               value ? cl::Value::True() : cl::Value::False());
}

extern "C" CL_EXPORT clover_handle clover_true(clover_context *ctx)
{
    return cl::allocate_handle(ctx, cl::Value::True());
}

extern "C" CL_EXPORT clover_handle clover_false(clover_context *ctx)
{
    return cl::allocate_handle(ctx, cl::Value::False());
}

extern "C" CL_EXPORT clover_handle clover_int_from_int64(clover_context *ctx,
                                                         int64_t value)
{
    cl::Expected<cl::Value> result =
        cl::int_value_from_int64(ctx->thread, value);
    if(result.has_exception())
    {
        return clover_propagate_error(ctx);
    }
    return cl::allocate_handle(ctx, result.value());
}

extern "C" CL_EXPORT clover_handle clover_int_from_uint64(clover_context *ctx,
                                                          uint64_t value)
{
    cl::Expected<cl::Value> result =
        cl::int_value_from_uint64(ctx->thread, value);
    if(result.has_exception())
    {
        return clover_propagate_error(ctx);
    }
    return cl::allocate_handle(ctx, result.value());
}

extern "C" CL_EXPORT clover_handle clover_float_from_double(clover_context *ctx,
                                                            double value)
{
    return cl::allocate_handle(
        ctx, ctx->thread->make_object_value<cl::Float>(value).raw_value());
}

extern "C" CL_EXPORT clover_handle
clover_string_from_utf8(clover_context *ctx, const char *utf8_value)
{
    if(utf8_value == nullptr)
    {
        return clover_propagate_error(ctx);
    }

    std::optional<cl::TValue<cl::String>> string =
        cl::try_make_string_from_utf8(ctx->thread,
                                      std::string_view(utf8_value));
    if(!string.has_value())
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"ValueError", L"native extension string must be valid UTF-8");
        return clover_propagate_error(ctx);
    }
    return cl::allocate_handle(ctx, string->raw_value());
}

extern "C" CL_EXPORT clover_handle clover_tuple_from_array(
    clover_context *ctx, const clover_handle *items, size_t count)
{
    if(items == nullptr && count != 0)
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"ValueError", L"native extension tuple items must not be null");
        return clover_propagate_error(ctx);
    }
    if(count > static_cast<size_t>(cl::value_smi_max))
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"OverflowError",
            L"tuple size is outside the supported native API range");
        return clover_propagate_error(ctx);
    }

    cl::TValue<cl::Tuple> tuple =
        ctx->thread->make_object_value<cl::Tuple>(count);
    for(size_t idx = 0; idx < count; ++idx)
    {
        cl::Value item = cl::resolve_handle(items[idx]);
        if(item.is_exception_marker())
        {
            return clover_propagate_error(ctx);
        }
        tuple.extract()->initialize_item_unchecked(ctx->thread, idx, item);
    }
    return cl::allocate_handle(ctx, tuple.raw_value());
}

extern "C" CL_EXPORT clover_handle clover_tuple_from_pair(clover_context *ctx,
                                                          clover_handle item0,
                                                          clover_handle item1)
{
    clover_handle items[] = {item0, item1};
    return clover_tuple_from_array(ctx, items, 2);
}

extern "C" CL_EXPORT clover_status clover_tuple_size(clover_context *ctx,
                                                     clover_handle value,
                                                     size_t *out)
{
    if(out != nullptr)
    {
        *out = 0;
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(!cl::has_native_layout<cl::Tuple>(unwrapped))
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"TypeError", L"value cannot be converted to tuple");
        return CLOVER_STATUS_ERROR;
    }

    *out = unwrapped.get_ptr<cl::Tuple>()->size();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_tuple_get_item(clover_context *ctx,
                                                         clover_handle value,
                                                         size_t index,
                                                         clover_handle *out)
{
    if(out != nullptr)
    {
        *out = cl::allocate_handle(ctx, cl::Value::None());
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(!cl::has_native_layout<cl::Tuple>(unwrapped))
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"TypeError", L"value cannot be converted to tuple");
        return CLOVER_STATUS_ERROR;
    }

    cl::Tuple *tuple = unwrapped.get_ptr<cl::Tuple>();
    if(index >= tuple->size())
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"IndexError", L"tuple index out of range");
        return CLOVER_STATUS_ERROR;
    }

    *out = cl::allocate_handle(ctx, tuple->item_unchecked(index));
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_string_as_utf8(clover_context *ctx,
                                                         clover_handle value,
                                                         char *out,
                                                         size_t out_capacity,
                                                         size_t *out_size)
{
    if(out_size != nullptr)
    {
        *out_size = 0;
    }
    if(out_size == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(!cl::has_native_layout<cl::String>(unwrapped))
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"TypeError", L"value cannot be converted to str");
        return CLOVER_STATUS_ERROR;
    }

    std::string encoded = cl::unicode::encode_utf8(
        cl::string_view(cl::TValue<cl::String>::from_value_assumed(unwrapped)));
    *out_size = encoded.size();
    if(out == nullptr)
    {
        return CLOVER_STATUS_OK;
    }
    if(out_capacity <= encoded.size())
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            L"OverflowError", L"native extension string buffer is too small");
        return CLOVER_STATUS_ERROR;
    }
    std::memcpy(out, encoded.data(), encoded.size());
    out[encoded.size()] = '\0';
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_float_as_double(clover_context *ctx,
                                                          clover_handle value,
                                                          double *out)
{
    if(out != nullptr)
    {
        *out = 0.0;
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if((unwrapped.as.integer & cl::value_not_smi_or_boolean_mask) == 0)
    {
        cl::Value integer_value;
        integer_value.as.integer =
            unwrapped.as.integer & cl::value_boolean_to_integer_mask;
        *out = static_cast<double>(integer_value.get_smi());
        return CLOVER_STATUS_OK;
    }
    if(cl::has_native_layout<cl::Float>(unwrapped))
    {
        *out = unwrapped.get_ptr<cl::Float>()->value();
        return CLOVER_STATUS_OK;
    }
    if(cl::has_native_layout<cl::BigInt>(unwrapped))
    {
        cl::Expected<double> result = cl::bigint_to_double(
            ctx->thread, unwrapped.get_ptr<cl::BigInt>()->view());
        if(result.has_exception())
        {
            return CLOVER_STATUS_ERROR;
        }
        *out = result.value();
        return CLOVER_STATUS_OK;
    }

    (void)ctx->thread->set_pending_builtin_exception_string(
        L"TypeError", L"value cannot be converted to float");
    return CLOVER_STATUS_ERROR;
}

extern "C" CL_EXPORT clover_status clover_int_as_int64(clover_context *ctx,
                                                       clover_handle value,
                                                       int64_t *out)
{
    if(out != nullptr)
    {
        *out = 0;
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(unwrapped.is_smi())
    {
        *out = unwrapped.get_smi();
        return CLOVER_STATUS_OK;
    }

    if(cl::has_native_layout<cl::BigInt>(unwrapped))
    {
        cl::Expected<int64_t> result = cl::bigint_to_int64(
            ctx->thread, unwrapped.get_ptr<cl::BigInt>()->view());
        if(result.has_exception())
        {
            return CLOVER_STATUS_ERROR;
        }
        *out = result.value();
        return CLOVER_STATUS_OK;
    }

    (void)ctx->thread->set_pending_builtin_exception_string(
        L"TypeError", L"value cannot be converted to int");
    return CLOVER_STATUS_ERROR;
}

extern "C" CL_EXPORT clover_status clover_int_as_uint64(clover_context *ctx,
                                                        clover_handle value,
                                                        uint64_t *out)
{
    if(out != nullptr)
    {
        *out = 0;
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::SmiViewStorage storage;
    cl::ConstBigIntView view;
    if(unwrapped.is_smi())
    {
        view = cl::smi_bigint_view(unwrapped.get_smi(), &storage);
    }
    else if(cl::has_native_layout<cl::BigInt>(unwrapped))
    {
        view = unwrapped.get_ptr<cl::BigInt>()->view();
    }
    else
    {
        return cl::set_extension_api_error(ctx, L"TypeError",
                                           L"value cannot be converted to int");
    }
    cl::Expected<uint64_t> result = cl::bigint_to_uint64(ctx->thread, view);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = result.value();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_int_as_uint32_mask(
    clover_context *ctx, clover_handle value, uint32_t *out)
{
    if(out == nullptr)
    {
        return cl::set_extension_api_error(ctx, L"ValueError",
                                           L"integer output must not be null");
    }
    *out = 0;
    if(value == 0)
    {
        return cl::set_extension_api_error(
            ctx, L"TypeError", L"native extension value handle is null");
    }
    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(!cl::is_intlike_value(unwrapped))
    {
        return cl::set_extension_api_error(ctx, L"TypeError",
                                           L"value cannot be converted to int");
    }
    cl::SmiViewStorage storage;
    cl::ConstBigIntView view =
        cl::intlike_value_bigint_view(unwrapped, &storage);
    static_assert(cl::kDigitBits == 32);
    uint32_t low = view.n_digits == 0 ? 0 : view.digits[0];
    // Unsigned subtraction implements negative values modulo 2**32.
    *out = view.signum < 0 ? uint32_t{0} - low : low;
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_handle clover_bytes_from_data(clover_context *ctx,
                                                          const uint8_t *data,
                                                          size_t size)
{
    if(data == nullptr && size != 0)
        return clover_raise_value_error(ctx,
                                        "native bytes data must not be null");
    if(size > static_cast<size_t>(cl::value_smi_max) ||
       size > SIZE_MAX - sizeof(cl::Bytes) - cl::value_ptr_granularity)
        return clover_raise_overflow_error(ctx, "byte string is too large");

    cl::TValue<cl::Bytes> bytes = ctx->thread->make_object_value<cl::Bytes>(
        std::span<const uint8_t>(data, size));
    return cl::allocate_handle(ctx, bytes.raw_value());
}

extern "C" CL_EXPORT clover_status clover_byteslike_size(clover_context *ctx,
                                                         clover_handle value,
                                                         size_t *out)
{
    if(out == nullptr)
    {
        return cl::set_extension_api_error(ctx, L"ValueError",
                                           L"size output must not be null");
    }
    *out = 0;
    auto result = cl::unwrap_byteslike(ctx, value);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Value payload = result.value();
    *out =
        cl::has_native_layout<cl::Bytes>(payload)
            ? static_cast<size_t>(payload.get_ptr<cl::Bytes>()->count.extract())
            : payload.get_ptr<cl::ByteArray>()->size();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_byteslike_with_readonly_data(
    clover_context *ctx, clover_handle value,
    clover_readonly_bytes_callback callback, void *state)
{
    if(callback == nullptr)
    {
        return cl::set_extension_api_error(ctx, L"ValueError",
                                           L"bytes callback must not be null");
    }
    auto result = cl::unwrap_byteslike(ctx, value);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    // The caller's input handle is rooted throughout this synchronous call.
    // No VM work or collection is permitted inside either borrow below.
    cl::Value payload = result.value();
    if(cl::has_native_layout<cl::Bytes>(payload))
    {
        cl::StackRoot<cl::TValue<cl::Bytes>> owner(
            ctx->thread, cl::TValue<cl::Bytes>::from_value_assumed(payload));
        auto bytes = cl::bytes_view(owner.value());
        callback(bytes.data(), bytes.size(), state);
    }
    else
    {
        cl::with_bytearray_writable_bytes(
            ctx->thread, cl::TValue<cl::ByteArray>::from_value_assumed(payload),
            [&](std::span<uint8_t> bytes) noexcept {
                callback(bytes.data(), bytes.size(), state);
            });
    }
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_is(clover_context *ctx,
                                             clover_handle left,
                                             clover_handle right, bool *out)
{
    if(out != nullptr)
    {
        *out = false;
    }
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Value unwrapped_left;
    cl::Value unwrapped_right;
    if(!cl::unwrap_extension_value(ctx, left, unwrapped_left) ||
       !cl::unwrap_extension_value(ctx, right, unwrapped_right))
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = cl::python_is(unwrapped_left, unwrapped_right);
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_check(clover_context *ctx,
                                                     clover_handle value,
                                                     bool *out)
{
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = false;

    cl::Value unwrapped;
    if(!cl::unwrap_extension_value(ctx, value, unwrapped))
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = cl::has_native_layout<cl::Dict>(unwrapped);
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_check_exact(clover_context *ctx,
                                                           clover_handle value,
                                                           bool *out)
{
    clover_status status = clover_dict_check(ctx, value, out);
    if(status != CLOVER_STATUS_OK)
    {
        return status;
    }
    if(!*out)
    {
        return CLOVER_STATUS_OK;
    }

    cl::Dict *dict = cl::resolve_handle(value).get_ptr<cl::Dict>();
    *out = dict->get_shape()->get_class() ==
           ctx->thread->get_machine()->dict_class();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_handle clover_dict_new(clover_context *ctx)
{
    return cl::allocate_handle(
        ctx, ctx->thread->make_object_value<cl::Dict>(ctx->thread).raw_value());
}

extern "C" CL_EXPORT clover_status clover_dict_clear(clover_context *ctx,
                                                     clover_handle dict)
{
    cl::Dict *unwrapped = cl::unwrap_dict(ctx, dict);
    if(unwrapped == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    unwrapped->clear();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_handle clover_dict_copy(clover_context *ctx,
                                                    clover_handle dict)
{
    cl::Dict *unwrapped = cl::unwrap_dict(ctx, dict);
    if(unwrapped == nullptr)
    {
        return clover_propagate_error(ctx);
    }
    return cl::allocate_handle(ctx, unwrapped->copy(ctx->thread).raw_value());
}

extern "C" CL_EXPORT clover_status clover_dict_size(clover_context *ctx,
                                                    clover_handle dict,
                                                    size_t *out)
{
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Dict *unwrapped = cl::unwrap_dict(ctx, dict);
    if(unwrapped == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = unwrapped->size();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_contains(clover_context *ctx,
                                                        clover_handle dict,
                                                        clover_handle key,
                                                        bool *out)
{
    if(out == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = false;
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(cl::can_use_string_keyed_dict(ctx->thread, unwrapped_dict,
                                     unwrapped_key))
    {
        auto result = unwrapped_dict->contains(ctx->thread, unwrapped_key);
        if(result.has_exception())
        {
            return CLOVER_STATUS_ERROR;
        }
        *out = result.value();
        return CLOVER_STATUS_OK;
    }
    cl::Value result = ctx->thread->call_clovervm_function(
        cl::builtin_dict_method(ctx->thread, L"__contains__"),
        cl::Value::from_oop(unwrapped_dict), unwrapped_key);
    if(result.is_exception_marker())
    {
        return CLOVER_STATUS_ERROR;
    }
    *out = result == cl::Value::True();
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_set_item(clover_context *ctx,
                                                        clover_handle dict,
                                                        clover_handle key,
                                                        clover_handle value)
{
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    cl::Value unwrapped_value;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key) ||
       !cl::unwrap_extension_value(ctx, value, unwrapped_value))
    {
        return CLOVER_STATUS_ERROR;
    }
    if(cl::can_use_string_keyed_dict(ctx->thread, unwrapped_dict,
                                     unwrapped_key))
    {
        return unwrapped_dict
                       ->set_item(ctx->thread, unwrapped_key, unwrapped_value)
                       .has_exception()
                   ? CLOVER_STATUS_ERROR
                   : CLOVER_STATUS_OK;
    }
    cl::Value result = ctx->thread->call_clovervm_function(
        cl::builtin_dict_method(ctx->thread, L"__setitem__"),
        cl::Value::from_oop(unwrapped_dict), unwrapped_key, unwrapped_value);
    return result.is_exception_marker() ? CLOVER_STATUS_ERROR
                                        : CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_del_item(clover_context *ctx,
                                                        clover_handle dict,
                                                        clover_handle key)
{
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key))
    {
        return CLOVER_STATUS_ERROR;
    }
    return unwrapped_dict->del_item(ctx->thread, unwrapped_key).has_exception()
               ? CLOVER_STATUS_ERROR
               : CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status
clover_dict_get_item(clover_context *ctx, clover_handle dict, clover_handle key,
                     bool *found, clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, found, out_value);
    if(found == nullptr || out_value == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key))
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Expected<cl::Dict::ItemResult> result =
        unwrapped_dict->get_item_if_present(ctx->thread, unwrapped_key);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    *found = result.value().found;
    if(*found)
    {
        *out_value = cl::allocate_handle(ctx, result.value().value);
    }
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_set_default(
    clover_context *ctx, clover_handle dict, clover_handle key,
    clover_handle default_value, bool *was_present, clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, was_present, out_value);
    if(was_present == nullptr || out_value == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    cl::Value unwrapped_default;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key) ||
       !cl::unwrap_extension_value(ctx, default_value, unwrapped_default))
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Expected<cl::Dict::SetDefaultResult> result =
        unwrapped_dict->setdefault_with_presence(ctx->thread, unwrapped_key,
                                                 unwrapped_default);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    *was_present = result.value().was_present;
    *out_value = cl::allocate_handle(ctx, result.value().value);
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_pop(clover_context *ctx,
                                                   clover_handle dict,
                                                   clover_handle key,
                                                   bool *found,
                                                   clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, found, out_value);
    if(found == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Dict *unwrapped_dict = cl::unwrap_dict(ctx, dict);
    cl::Value unwrapped_key;
    if(unwrapped_dict == nullptr ||
       !cl::unwrap_extension_value(ctx, key, unwrapped_key))
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Expected<cl::Dict::ItemResult> result =
        unwrapped_dict->pop_item_if_present(ctx->thread, unwrapped_key);
    if(result.has_exception())
    {
        return CLOVER_STATUS_ERROR;
    }
    *found = result.value().found;
    if(*found && out_value != nullptr)
    {
        *out_value = cl::allocate_handle(ctx, result.value().value);
    }
    return CLOVER_STATUS_OK;
}

extern "C" CL_EXPORT clover_status clover_dict_contains_string(
    clover_context *ctx, clover_handle dict, const char *key, bool *out)
{
    auto string = cl::decode_dict_string_key(ctx, key);
    if(!string.has_value())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::StackRoot<cl::TValue<cl::String>> name(ctx->thread, *string);
    return clover_dict_contains(
        ctx, dict, cl::allocate_handle(ctx, name.raw_value()), out);
}

extern "C" CL_EXPORT clover_status
clover_dict_set_item_string(clover_context *ctx, clover_handle dict,
                            const char *key, clover_handle value)
{
    auto string = cl::decode_dict_string_key(ctx, key);
    if(!string.has_value())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::StackRoot<cl::TValue<cl::String>> name(ctx->thread, *string);
    return clover_dict_set_item(
        ctx, dict, cl::allocate_handle(ctx, name.raw_value()), value);
}

extern "C" CL_EXPORT clover_status clover_dict_del_item_string(
    clover_context *ctx, clover_handle dict, const char *key)
{
    auto string = cl::decode_dict_string_key(ctx, key);
    if(!string.has_value())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::StackRoot<cl::TValue<cl::String>> name(ctx->thread, *string);
    return clover_dict_del_item(ctx, dict,
                                cl::allocate_handle(ctx, name.raw_value()));
}

extern "C" CL_EXPORT clover_status clover_dict_get_item_string(
    clover_context *ctx, clover_handle dict, const char *key, bool *found,
    clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, found, out_value);
    auto string = cl::decode_dict_string_key(ctx, key);
    if(!string.has_value())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::StackRoot<cl::TValue<cl::String>> name(ctx->thread, *string);
    return clover_dict_get_item(ctx, dict,
                                cl::allocate_handle(ctx, name.raw_value()),
                                found, out_value);
}

extern "C" CL_EXPORT clover_status
clover_dict_pop_string(clover_context *ctx, clover_handle dict, const char *key,
                       bool *found, clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, found, out_value);
    auto string = cl::decode_dict_string_key(ctx, key);
    if(!string.has_value())
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::StackRoot<cl::TValue<cl::String>> name(ctx->thread, *string);
    return clover_dict_pop(ctx, dict,
                           cl::allocate_handle(ctx, name.raw_value()), found,
                           out_value);
}

extern "C" CL_EXPORT clover_handle clover_dict_keys(clover_context *ctx,
                                                    clover_handle dict)
{
    return cl::dict_snapshot(ctx, dict, cl::DictSnapshotKind::Keys);
}

extern "C" CL_EXPORT clover_handle clover_dict_values(clover_context *ctx,
                                                      clover_handle dict)
{
    return cl::dict_snapshot(ctx, dict, cl::DictSnapshotKind::Values);
}

extern "C" CL_EXPORT clover_handle clover_dict_items(clover_context *ctx,
                                                     clover_handle dict)
{
    return cl::dict_snapshot(ctx, dict, cl::DictSnapshotKind::Items);
}

extern "C" CL_EXPORT clover_status
clover_dict_next(clover_context *ctx, clover_handle dict, size_t *position,
                 bool *found, clover_handle *out_key, clover_handle *out_value)
{
    cl::initialize_item_outputs(ctx, found, out_key);
    if(out_value != nullptr)
    {
        *out_value = cl::allocate_handle(ctx, cl::Value::None());
    }
    if(position == nullptr || found == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }
    cl::Dict *unwrapped = cl::unwrap_dict(ctx, dict);
    if(unwrapped == nullptr)
    {
        return CLOVER_STATUS_ERROR;
    }

    cl::Dict::EntryView entry{cl::Value::None(), cl::Value::None()};
    while(*position < unwrapped->entry_storage_size())
    {
        size_t idx = (*position)++;
        if(!unwrapped->entry_at(idx, entry))
        {
            continue;
        }
        *found = true;
        if(out_key != nullptr)
        {
            *out_key = cl::allocate_handle(ctx, entry.key);
        }
        if(out_value != nullptr)
        {
            *out_value = cl::allocate_handle(ctx, entry.value);
        }
        return CLOVER_STATUS_OK;
    }
    return CLOVER_STATUS_OK;
}

static clover_handle clover_raise_builtin_error(clover_context *ctx,
                                                const wchar_t *type_name,
                                                const char *utf8_message)
{
    std::optional<std::wstring> decoded_message =
        cl::unicode::decode_utf8_c_string(utf8_message);
    if(decoded_message.has_value())
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            type_name, decoded_message->c_str());
    }
    else
    {
        (void)ctx->thread->set_pending_builtin_exception_string(
            type_name, L"native extension error message must be valid UTF-8");
    }
    return clover_propagate_error(ctx);
}

extern "C" CL_EXPORT clover_handle
clover_raise_overflow_error(clover_context *ctx, const char *utf8_message)
{
    return clover_raise_builtin_error(ctx, L"OverflowError", utf8_message);
}

extern "C" CL_EXPORT clover_handle
clover_raise_value_error(clover_context *ctx, const char *utf8_message)
{
    return clover_raise_builtin_error(ctx, L"ValueError", utf8_message);
}

extern "C" CL_EXPORT clover_handle clover_raise_os_error(
    clover_context *ctx, int error_number, const char *utf8_message,
    clover_handle filename, clover_handle filename2)
{
    cl::Value path, path2;
    if(!cl::unwrap_extension_value(ctx, filename, path) ||
       !cl::unwrap_extension_value(ctx, filename2, path2))
        return clover_propagate_error(ctx);
    if(utf8_message == nullptr)
        return clover_raise_value_error(
            ctx, "native extension error message must not be null");
    std::optional<cl::TValue<cl::String>> message =
        cl::try_make_string_from_utf8(ctx->thread,
                                      std::string_view(utf8_message));
    if(!message.has_value())
        return clover_raise_value_error(
            ctx, "native extension error message must be valid UTF-8");
    return cl::allocate_handle(
        ctx,
        cl::raise_os_error(ctx->thread, error_number, *message, path, path2));
}

extern "C" CL_EXPORT clover_handle clover_propagate_error(clover_context *ctx)
{
    return cl::allocate_handle(ctx, cl::Value::exception_marker());
}
