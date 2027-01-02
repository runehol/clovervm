#include "builtin_types/bytes.h"
#include "builtin_types/binary_case.h"
#include "builtin_types/binary_hex.h"
#include "builtin_types/binary_split.h"
#include "builtin_types/binary_strip.h"
#include "builtin_types/bytearray.h"
#include "builtin_types/line_tab.h"
#include "builtin_types/padding.h"
#include "memory/root.h"

#include "builtin_types/hash.h"
#include "builtin_types/int.h"
#include "builtin_types/join.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/search_range.h"
#include "builtin_types/slice.h"
#include "builtin_types/string_builder.h"
#include "builtin_types/tail_match.h"
#include "builtin_types/tuple.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <cassert>
#include <compare>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace cl
{
    static Value require_bytes_receiver(ThreadState *thread, Value self,
                                        const wchar_t *method_name)
    {
        if(!has_native_layout<Bytes>(self))
        {
            std::wstring message = L"bytes.";
            message += method_name;
            message += L" expects a bytes receiver";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        return Value::None();
    }

    template <BinaryCase Mode>
    [[nodiscard]] static Value native_case(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, binary_case_name<Mode>()));
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        const auto count = source.extract()->count.value();
        if(count.extract() == 0 &&
           thread->class_of_value(self) == thread->get_machine()->bytes_class())
            return self;
        auto result = thread->make_object_value<Bytes>(count);
        // Allocation is complete before acquiring either payload pointer.
        transform_binary_case<Mode>(source.extract()->data,
                                    result.extract()->data,
                                    static_cast<size_t>(count.extract()));
        return result.raw_value();
    }

    static Value require_bytes_argument(ThreadState *thread, Value value,
                                        const wchar_t *message)
    {
        if(!has_native_layout<Bytes>(value))
        {
            return thread->set_pending_builtin_exception_string(L"TypeError",
                                                                message);
        }
        return Value::None();
    }

    static Expected<uint8_t> value_to_byte(ThreadState *thread, Value value)
    {
        if(!is_exact_int_value(value))
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"TypeError", L"bytes item must be an integer");
        }

        SmiViewStorage value_storage;
        SmiViewStorage lower_storage;
        SmiViewStorage upper_storage;
        ConstBigIntView value_view =
            exact_int_value_bigint_view(value, &value_storage);
        ConstBigIntView lower = smi_bigint_view(0, &lower_storage);
        ConstBigIntView upper = smi_bigint_view(255, &upper_storage);
        if(compare_bigint(value_view, lower) < 0 ||
           compare_bigint(value_view, upper) > 0)
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"ValueError", L"bytes must be in range(0, 256)");
        }

        TValue<SMI> smi = TValue<SMI>::from_smi(0);
        Expected<IntToSmiStatus> status =
            try_exact_int_value_to_smi(thread, value, &smi);
        if(status.has_exception())
        {
            return Expected<uint8_t>::propagate_exception(thread);
        }
        assert(status.value() == IntToSmiStatus::Converted);
        int64_t raw = smi.extract();
        return Expected<uint8_t>::ok(static_cast<uint8_t>(raw));
    }

    static Expected<std::vector<uint8_t>> bytes_from_list(ThreadState *thread,
                                                          List *list)
    {
        std::vector<uint8_t> result;
        result.reserve(list->size());
        for(size_t idx = 0; idx < list->size(); ++idx)
        {
            result.push_back(
                CL_TRY(value_to_byte(thread, list->item_unchecked(idx))));
        }
        return Expected<std::vector<uint8_t>>::ok(std::move(result));
    }

    static Expected<std::vector<uint8_t>> bytes_from_tuple(ThreadState *thread,
                                                           Tuple *tuple)
    {
        std::vector<uint8_t> result;
        result.reserve(tuple->size());
        for(size_t idx = 0; idx < tuple->size(); ++idx)
        {
            result.push_back(
                CL_TRY(value_to_byte(thread, tuple->item_unchecked(idx))));
        }
        return Expected<std::vector<uint8_t>>::ok(std::move(result));
    }

    [[nodiscard]] static Expected<TValue<SMI>>
    bytes_count_to_smi(ThreadState *thread, Value source)
    {
        assert(is_intlike_value(source));
        // Convert before checking the sign: an out-of-int64 negative count
        // raises OverflowError rather than ValueError.
        SmiViewStorage storage;
        int64_t count = CL_TRY(bigint_to_int64(
            thread, intlike_value_bigint_view(source, &storage)));
        if(count < 0)
        {
            return Expected<TValue<SMI>>::raise_exception(thread, L"ValueError",
                                                          L"negative count");
        }
        if(count > value_smi_max)
        {
            return Expected<TValue<SMI>>::raise_exception(
                thread, L"OverflowError", L"bytes count exceeds storage limit");
        }
        return Expected<TValue<SMI>>::ok(TValue<SMI>::from_smi(count));
    }

    static TValue<Bytes> allocate_zero_filled_bytes(ThreadState *thread,
                                                    TValue<ClassObject> cls,
                                                    TValue<SMI> count)
    {
        TValue<Bytes> result =
            thread->make_internal_value<Bytes>(cls.extract(), count);
        std::memset(result.extract()->data, 0,
                    static_cast<size_t>(count.extract()));
        return result;
    }

    [[nodiscard]] NOINLINE static Value
    bytes_new_subclass_slow(ThreadState *thread, Value cls_value, Value source)
    {
        if(!has_native_layout<ClassObject>(cls_value))
        {
            TValue<String> name = thread->class_of_value(cls_value)->get_name();
            std::wstring message =
                L"bytes.__new__(X): X is not a type object (";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message += L")";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        TValue<ClassObject> cls =
            TValue<ClassObject>::from_value_assumed(cls_value);
        if(!is_subclass_of(cls.extract(), thread->get_machine()->bytes_class()))
        {
            TValue<String> name = cls.extract()->get_name();
            std::wstring class_name(name.extract()->data,
                                    size_t(name.extract()->count.extract()));
            std::wstring message = L"bytes.__new__(" + class_name + L"): " +
                                   class_name + L" is not a subtype of bytes";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        assert(cls.extract()->instance_native_layout_id() ==
               NativeLayoutId::Bytes);
        assert(cls.extract()->get_instance_inline_slot_capacity() == 0);
        if(is_intlike_value(source))
        {
            TValue<SMI> count = CL_TRY(bytes_count_to_smi(thread, source));
            return allocate_zero_filled_bytes(thread, cls, count).raw_value();
        }
        if(has_native_layout<ByteArray>(source))
        {
            return thread
                ->make_internal_value<Bytes>(
                    cls.extract(), source.get_ptr<ByteArray>()->view())
                .raw_value();
        }
        if(has_native_layout<Bytes>(source))
        {
            return thread
                ->make_internal_value<Bytes>(
                    cls.extract(),
                    bytes_view(TValue<Bytes>::from_value_assumed(source)))
                .raw_value();
        }
        if(has_native_layout<List>(source))
        {
            std::vector<uint8_t> bytes =
                CL_TRY(bytes_from_list(thread, source.get_ptr<List>()));
            return thread
                ->make_internal_value<Bytes>(cls.extract(),
                                             std::span<const uint8_t>(bytes))
                .raw_value();
        }
        if(has_native_layout<Tuple>(source))
        {
            std::vector<uint8_t> bytes =
                CL_TRY(bytes_from_tuple(thread, source.get_ptr<Tuple>()));
            return thread
                ->make_internal_value<Bytes>(cls.extract(),
                                             std::span<const uint8_t>(bytes))
                .raw_value();
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"cannot convert object to bytes");
    }

    [[nodiscard]] static Value native_bytes_new(ThreadState *thread,
                                                Value cls_value, Value source)
    {
        if(cls_value != Value::from_oop(thread->get_machine()->bytes_class()))
        {
            return bytes_new_subclass_slow(thread, cls_value, source);
        }
        if(is_intlike_value(source))
        {
            TValue<SMI> count = CL_TRY(bytes_count_to_smi(thread, source));
            return allocate_zero_filled_bytes(
                       thread,
                       TValue<ClassObject>::from_value_assumed(cls_value),
                       count)
                .raw_value();
        }
        if(has_native_layout<ByteArray>(source))
        {
            return thread
                ->make_object_value<Bytes>(source.get_ptr<ByteArray>()->view())
                .raw_value();
        }
        if(has_native_layout<Bytes>(source))
        {
            if(source.get_ptr<Bytes>()->get_shape()->get_class() ==
               thread->get_machine()->bytes_class())
            {
                return source;
            }
            return thread
                ->make_object_value<Bytes>(
                    bytes_view(TValue<Bytes>::from_value_assumed(source)))
                .raw_value();
        }
        if(has_native_layout<List>(source))
        {
            std::vector<uint8_t> bytes =
                CL_TRY(bytes_from_list(thread, source.get_ptr<List>()));
            return thread
                ->make_object_value<Bytes>(std::span<const uint8_t>(bytes))
                .raw_value();
        }
        if(has_native_layout<Tuple>(source))
        {
            std::vector<uint8_t> bytes =
                CL_TRY(bytes_from_tuple(thread, source.get_ptr<Tuple>()));
            return thread
                ->make_object_value<Bytes>(std::span<const uint8_t>(bytes))
                .raw_value();
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"cannot convert object to bytes");
    }

    static Value native_bytes_repr(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"__repr__"));
        return bytes_repr(thread, TValue<Bytes>::from_value_assumed(self))
            .raw_value();
    }

    static Value native_bytes_len(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"__len__"));
        return self.get_ptr<Bytes>()->count.raw_value();
    }

    static Value native_bytes_hash(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"__hash__"));
        return bytes_hash_normalized(TValue<Bytes>::from_value_assumed(self))
            .raw_value();
    }

    static Value native_bytes_add(ThreadState *thread, Value left_value,
                                  Value right_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, left_value, L"__add__"));
        if(!has_native_layout<Bytes>(right_value))
        {
            return Value::NotImplemented();
        }
        return left_value.get_ptr<Bytes>()
            ->concat(thread, right_value.get_ptr<Bytes>())
            .raw_value();
    }

    struct BytesEqOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__eq__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_eq(left, right) ? Value::True() : Value::False();
        }
    };

    struct BytesNeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__ne__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_eq(left, right) ? Value::False() : Value::True();
        }
    };

    struct BytesLtOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__lt__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_compare(left, right) < 0 ? Value::True()
                                                  : Value::False();
        }
    };

    struct BytesLeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__le__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_compare(left, right) <= 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct BytesGtOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__gt__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_compare(left, right) > 0 ? Value::True()
                                                  : Value::False();
        }
    };

    struct BytesGeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"bytes.__ge__ expects a bytes receiver";

        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            (void)thread;
            return bytes_compare(left, right) >= 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct BytesAddOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::Allocate;
        Value operator()(ThreadState *thread, TValue<Bytes> left,
                         TValue<Bytes> right) const
        {
            return left.extract()->concat(thread, right.extract()).raw_value();
        }
    };

    template <typename Operator>
    static Value native_bytes_compare_operator(ThreadState *thread, Value self,
                                               Value other)
    {
        if(!has_native_layout<Bytes>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operator::receiver_error);
        }
        if(!has_native_layout<Bytes>(other))
        {
            return Value::NotImplemented();
        }
        return Operator{}(thread, TValue<Bytes>::from_value_assumed(self),
                          TValue<Bytes>::from_value_assumed(other));
    }

    template <typename Operator>
    static Value trusted_bytes_bytes_operator(ThreadState *thread,
                                              Value left_value,
                                              Value right_value)
    {
        return Operator{}(thread, TValue<Bytes>::from_value_assumed(left_value),
                          TValue<Bytes>::from_value_assumed(right_value));
    }

    static ShapeKey bytes_instance_key(VirtualMachine *vm)
    {
        return ShapeKey::from_shape(
            vm->bytes_class()->get_instance_root_shape());
    }

    template <typename Operator>
    static TrustedResolution resolve_trusted_bytes_bytes_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key)
    {
        ShapeKey bytes_key = bytes_instance_key(vm);
        if(operand0_key == bytes_key && operand1_key == bytes_key)
        {
            return TrustedHandlerDefinition<
                trusted_bytes_bytes_operator<Operator>,
                Operator::effects>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename NormalOperator, typename ReflectedOperator>
    static TrustedResolution resolve_trusted_bytes_bytes_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(order == TrustedHandlerOperandOrder::Reflected)
        {
            return resolve_trusted_bytes_bytes_handler<ReflectedOperator>(
                vm, operand0_key, operand1_key);
        }
        return resolve_trusted_bytes_bytes_handler<NormalOperator>(
            vm, operand0_key, operand1_key);
    }

    static Value trusted_bytes_hash(ThreadState *thread, Value value)
    {
        (void)thread;
        return bytes_hash_normalized(TValue<Bytes>::from_value_assumed(value))
            .raw_value();
    }

    static TrustedResolution resolve_trusted_bytes_hash_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)operand1_key;
        (void)order;
        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(operand0_key == bytes_instance_key(vm))
        {
            return TrustedHandlerDefinition<
                trusted_bytes_hash, TrustedHandlerEffects::None>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static Value native_bytes_getitem(ThreadState *thread, Value self,
                                      Value index_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"__getitem__"));
        if(has_native_layout<Slice>(index_value))
        {
            TValue<Slice> slice =
                TValue<Slice>::from_value_assumed(index_value);
            if(slice.extract()->step.raw_value().is_none())
            {
                NormalizedNonstridedSlice normalized =
                    CL_TRY(normalize_nonstrided_slice_for_length(
                        thread, slice, self.get_ptr<Bytes>()->count.extract()));
                return self.get_ptr<Bytes>()
                    ->get_slice(thread, normalized)
                    .raw_value();
            }
            NormalizedGeneralSlice normalized =
                CL_TRY(normalize_general_slice_for_length(
                    thread, slice, self.get_ptr<Bytes>()->count.extract()));
            return self.get_ptr<Bytes>()
                ->get_slice(thread, normalized)
                .raw_value();
        }

        TValue<SMI> index = TValue<SMI>::from_smi(0);
        Expected<IntToSmiStatus> status =
            try_exact_int_value_to_smi(thread, index_value, &index);
        if(status.has_exception())
        {
            return Value::exception_marker();
        }
        if(status.value() == IntToSmiStatus::NotInt)
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"bytes indices must be integers or slices");
        }
        return self.get_ptr<Bytes>()->byte_at(thread, index.extract());
    }

    static Value trusted_bytes_getitem_smi_handler(ThreadState *thread,
                                                   Value self,
                                                   Value index_value)
    {
        return self.get_ptr<Bytes>()->byte_at(thread, index_value.get_smi());
    }

    static Value trusted_bytes_getitem_nonstrided_slice_handler(
        ThreadState *thread, Value self, Value index_value)
    {
        TValue<Slice> slice = TValue<Slice>::from_value_assumed(index_value);
        NormalizedNonstridedSlice normalized =
            CL_TRY(normalize_nonstrided_slice_for_length(
                thread, slice,
                static_cast<int64_t>(self.get_ptr<Bytes>()->count.extract())));
        return self.get_ptr<Bytes>()->get_slice(thread, normalized).raw_value();
    }

    static Value
    trusted_bytes_getitem_general_slice_handler(ThreadState *thread, Value self,
                                                Value index_value)
    {
        TValue<Slice> slice = TValue<Slice>::from_value_assumed(index_value);
        NormalizedGeneralSlice normalized =
            CL_TRY(normalize_general_slice_for_length(
                thread, slice,
                static_cast<int64_t>(self.get_ptr<Bytes>()->count.extract())));
        return self.get_ptr<Bytes>()->get_slice(thread, normalized).raw_value();
    }

    static TrustedResolution resolve_trusted_bytes_getitem_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(container_key != bytes_instance_key(vm))
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(key_key == ShapeKey::from_value(Value::from_smi(0)))
        {
            return TrustedHandlerDefinition<
                trusted_bytes_getitem_smi_handler,
                TrustedHandlerEffects::MayRaise>::resolution();
        }
        if(key_key == ShapeKey::from_shape(vm->slice_step_none_shape()))
        {
            return TrustedHandlerDefinition<
                trusted_bytes_getitem_nonstrided_slice_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        if(key_key == ShapeKey::from_shape(vm->slice_general_shape()))
        {
            return TrustedHandlerDefinition<
                trusted_bytes_getitem_general_slice_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static Expected<uint8_t> contains_needle_as_byte(ThreadState *thread,
                                                     Value needle)
    {
        TValue<SMI> smi = TValue<SMI>::from_smi(0);
        Expected<IntToSmiStatus> status =
            try_exact_int_value_to_smi(thread, needle, &smi);
        if(status.has_exception())
        {
            return Expected<uint8_t>::propagate_exception(thread);
        }
        if(status.value() == IntToSmiStatus::NotInt)
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"TypeError",
                L"a bytes-like object or integer is required, not other");
        }
        int64_t raw = smi.extract();
        if(raw < 0 || raw > 255)
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"ValueError", L"byte must be in range(0, 256)");
        }
        return Expected<uint8_t>::ok(static_cast<uint8_t>(raw));
    }

    static Expected<uint8_t> method_needle_as_byte(ThreadState *thread,
                                                   Value needle)
    {
        if(!is_intlike_value(needle))
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"TypeError",
                L"a bytes-like object is required, not other");
        }

        SmiViewStorage value_storage;
        SmiViewStorage lower_storage;
        SmiViewStorage upper_storage;
        ConstBigIntView value_view =
            intlike_value_bigint_view(needle, &value_storage);
        ConstBigIntView lower = smi_bigint_view(0, &lower_storage);
        ConstBigIntView upper = smi_bigint_view(255, &upper_storage);
        if(compare_bigint(value_view, lower) < 0 ||
           compare_bigint(value_view, upper) > 0)
        {
            return Expected<uint8_t>::raise_exception(
                thread, L"ValueError", L"byte must be in range(0, 256)");
        }

        TValue<SMI> smi = CL_TRY(try_intlike_value_to_smi(thread, needle));
        return Expected<uint8_t>::ok(static_cast<uint8_t>(smi.extract()));
    }

    static Value require_smi_argument(ThreadState *thread, Value value,
                                      const wchar_t *message, int64_t &out)
    {
        TValue<SMI> smi =
            CL_TRY(try_intlike_value_to_smi(thread, value, message));
        out = smi.extract();
        return Value::None();
    }

    [[nodiscard]] static Value
    normalize_bytes_range(ThreadState *thread, Value self, Value start_value,
                          Value end_value, size_t &start, size_t &end)
    {
        return normalize_search_range(thread,
                                      self.get_ptr<Bytes>()->count.extract(),
                                      start_value, end_value, start, end);
    }

    static Value native_bytes_contains(ThreadState *thread, Value self,
                                       Value needle_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"__contains__"));
        if(has_native_layout<Bytes>(needle_value))
        {
            return self.get_ptr<Bytes>()->find(needle_value.get_ptr<Bytes>()) >=
                           0
                       ? Value::True()
                       : Value::False();
        }
        uint8_t byte = CL_TRY(contains_needle_as_byte(thread, needle_value));
        return self.get_ptr<Bytes>()->contains_byte(byte) ? Value::True()
                                                          : Value::False();
    }

    static Value trusted_bytes_contains_handler(ThreadState *thread, Value self,
                                                Value needle_value)
    {
        return native_bytes_contains(thread, self, needle_value);
    }

    static TrustedResolution resolve_trusted_bytes_contains_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)key_key;
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(container_key == bytes_instance_key(vm))
        {
            return TrustedHandlerDefinition<
                trusted_bytes_contains_handler,
                TrustedHandlerEffects::MayRaise>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <TailMatch Tail>
    [[nodiscard]] static Value
    native_bytes_tailmatch(ThreadState *thread, Value self, Value candidate,
                           Value start_value, Value end_value)
    {
        constexpr const wchar_t *method =
            Tail == TailMatch::Prefix ? L"startswith" : L"endswith";
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, method));
        size_t start, end;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        return match_tail_candidates<Tail>(
            thread, TValue<Bytes>::from_value_assumed(self), candidate, start,
            end,
            Tail == TailMatch::Prefix
                ? L"startswith first arg must be bytes or a tuple of bytes"
                : L"endswith first arg must be bytes or a tuple of bytes",
            Tail == TailMatch::Prefix
                ? L"tuple for startswith must only contain bytes"
                : L"tuple for endswith must only contain bytes");
    }

    static Value native_bytes_find(ThreadState *thread, Value self,
                                   Value needle_value, Value start_value,
                                   Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"find"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        if(is_intlike_value(needle_value))
        {
            uint8_t needle =
                CL_TRY(method_needle_as_byte(thread, needle_value));
            return Value::from_smi(
                self.get_ptr<Bytes>()->find_byte(needle, start, end));
        }
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, needle_value, L"must be bytes, not other"));
        return Value::from_smi(self.get_ptr<Bytes>()->find(
            needle_value.get_ptr<Bytes>(), start, end));
    }

    static Value native_bytes_rfind(ThreadState *thread, Value self,
                                    Value needle_value, Value start_value,
                                    Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"rfind"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        if(is_intlike_value(needle_value))
        {
            uint8_t needle =
                CL_TRY(method_needle_as_byte(thread, needle_value));
            return Value::from_smi(
                self.get_ptr<Bytes>()->rfind_byte(needle, start, end));
        }
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, needle_value, L"must be bytes, not other"));
        return Value::from_smi(self.get_ptr<Bytes>()->rfind(
            needle_value.get_ptr<Bytes>(), start, end));
    }

    static Value native_bytes_index(ThreadState *thread, Value self,
                                    Value needle_value, Value start_value,
                                    Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"index"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        if(is_intlike_value(needle_value))
        {
            uint8_t needle =
                CL_TRY(method_needle_as_byte(thread, needle_value));
            return self.get_ptr<Bytes>()->index_byte(thread, needle, start,
                                                     end);
        }
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, needle_value, L"must be bytes, not other"));
        return self.get_ptr<Bytes>()->index(
            thread, needle_value.get_ptr<Bytes>(), start, end);
    }

    static Value native_bytes_rindex(ThreadState *thread, Value self,
                                     Value needle_value, Value start_value,
                                     Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"rindex"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        if(is_intlike_value(needle_value))
        {
            uint8_t needle =
                CL_TRY(method_needle_as_byte(thread, needle_value));
            return self.get_ptr<Bytes>()->rindex_byte(thread, needle, start,
                                                      end);
        }
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, needle_value, L"must be bytes, not other"));
        return self.get_ptr<Bytes>()->rindex(
            thread, needle_value.get_ptr<Bytes>(), start, end);
    }

    static Value native_bytes_count(ThreadState *thread, Value self,
                                    Value needle_value, Value start_value,
                                    Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"count"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_bytes_range(thread, self, start_value,
                                                     end_value, start, end));
        if(is_intlike_value(needle_value))
        {
            uint8_t needle =
                CL_TRY(method_needle_as_byte(thread, needle_value));
            return Value::from_smi(
                self.get_ptr<Bytes>()->count_byte(needle, start, end));
        }
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, needle_value, L"must be bytes, not other"));
        return Value::from_smi(self.get_ptr<Bytes>()->count_subsequence(
            needle_value.get_ptr<Bytes>(), start, end));
    }

    static Value native_bytes_removeprefix(ThreadState *thread, Value self,
                                           Value prefix_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"removeprefix"));
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, prefix_value, L"removeprefix first arg must be bytes"));
        return self.get_ptr<Bytes>()
            ->removeprefix(thread, prefix_value.get_ptr<Bytes>())
            .raw_value();
    }

    static Value native_bytes_removesuffix(ThreadState *thread, Value self,
                                           Value suffix_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"removesuffix"));
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, suffix_value, L"removesuffix first arg must be bytes"));
        return self.get_ptr<Bytes>()
            ->removesuffix(thread, suffix_value.get_ptr<Bytes>())
            .raw_value();
    }

    // Exact sequences need no managed callbacks. Other sources are fully
    // materialized by the Python wrapper before any element is inspected.
    [[nodiscard]] static Value
    native_bytes_join_sequence(ThreadState *thread, Value self, Value source)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"join"));
        if(source.is_ptr())
        {
            auto *cls = source.get_ptr<Object>()->get_shape()->get_class();
            auto *vm = thread->get_machine();
            if(cls == vm->list_class() || cls == vm->tuple_class())
                return source;
        }
        return Value::None();
    }

    [[nodiscard]] static Value
    native_bytes_join_finish(ThreadState *thread, Value self, Value sequence)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"join"));
        return join_sequence<Bytes, uint8_t>(
            thread, TValue<Bytes>::from_value_assumed(self), sequence,
            [](Value item) -> std::optional<std::span<const uint8_t>> {
                if(has_native_layout<Bytes>(item))
                    return bytes_view(TValue<Bytes>::from_value_assumed(item));
                if(has_native_layout<ByteArray>(item))
                    return item.get_ptr<ByteArray>()->view();
                return std::nullopt;
            },
            L"a bytes-like object", L"join() result is too long");
    }

    static Value require_bytes_separator(ThreadState *thread, Value value)
    {
        if(has_native_layout<Bytes>(value) ||
           has_native_layout<ByteArray>(value))
        {
            return Value::None();
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"separator must be bytes or bytearray");
    }

    // Views are used only during the synchronous scan, without VM allocation,
    // callbacks, mutation, or safepoints. Only offsets survive result
    // allocation.
    static std::string_view bytes_split_view(Value value)
    {
        auto view = has_native_layout<Bytes>(value)
                        ? bytes_view(TValue<Bytes>::from_value_assumed(value))
                        : value.get_ptr<ByteArray>()->view();
        return {reinterpret_cast<const char *>(view.data()), view.size()};
    }

    static TValue<Bytes> copy_bytes_piece(ThreadState *thread,
                                          TValue<Bytes> source,
                                          BinarySplitPiece piece)
    {
        StackRoot<TValue<Bytes>> owner(thread, source);
        auto result = thread->make_object_value<Bytes>(
            TValue<SMI>::from_smi(static_cast<int64_t>(piece.size)));
        // Acquire the payload after allocation, and finish copying before any
        // further allocation or managed operation.
        if(piece.size != 0)
        {
            std::memcpy(result.extract()->data,
                        owner.extract()->data + piece.start, piece.size);
        }
        return result;
    }

    template <StripMode Mode>
    [[nodiscard]] static Value native_bytes_strip(ThreadState *thread,
                                                  Value self, Value chars)
    {
        constexpr const wchar_t *method = Mode == StripMode::Both   ? L"strip"
                                          : Mode == StripMode::Left ? L"lstrip"
                                                                    : L"rstrip";
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, method));
        if(!chars.is_none() && !has_native_layout<Bytes>(chars) &&
           !has_native_layout<ByteArray>(chars))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"strip chars must be bytes or bytearray");
        }
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        StackRoot<Value> chars_owner(thread, chars);
        StripRange range;
        {
            std::optional<std::string_view> charset;
            if(!chars.is_none())
                charset = bytes_split_view(chars_owner.value());
            range = scan_binary_strip(bytes_split_view(source.raw_value()),
                                      charset, Mode);
        }
        if(range.start == 0 &&
           range.size == size_t(source.extract()->count.extract()) &&
           source.extract()->get_shape()->get_class() ==
               thread->get_machine()->bytes_class())
        {
            return source.raw_value();
        }
        return copy_bytes_piece(thread, source.value(),
                                {range.start, range.size})
            .raw_value();
    }

    template <PaddingKind Kind>
    [[nodiscard]] static Value pad_bytes(ThreadState *thread,
                                         TValue<Bytes> source, int64_t width,
                                         uint8_t fill)
    {
        StackRoot<TValue<Bytes>> owner(thread, source);
        size_t length = static_cast<size_t>(owner.extract()->count.extract());
        const size_t limit =
            std::min(size_t(value_smi_max),
                     std::numeric_limits<size_t>::max() - sizeof(Bytes));
        auto plan = plan_padding(length, width, limit, Kind);
        if(!plan)
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"padded bytes exceeds storage limit");
        if(plan->size == length && thread->class_of_value(source.raw_value()) ==
                                       thread->get_machine()->bytes_class())
            return source.raw_value();
        TValue<Bytes> result = thread->make_object_value<Bytes>(
            TValue<SMI>::from_smi(static_cast<int64_t>(plan->size)));
        // Allocation is complete. Reacquire payloads before the native
        // fill; no callbacks, mutation or safepoints occur while borrowed.
        write_padding(bytes_view(owner.value()), fill, *plan,
                      std::span<uint8_t>(result.extract()->data, plan->size),
                      Kind);
        return result.raw_value();
    }

    template <PaddingKind Kind>
    [[nodiscard]] static Value
    native_bytes_justify(ThreadState *thread, Value self, Value width_value,
                         Value fill)
    {
        constexpr const wchar_t *method = Kind == PaddingKind::Left ? L"ljust"
                                          : Kind == PaddingKind::Right
                                              ? L"rjust"
                                              : L"center";
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, method));
        int64_t width = CL_TRY(stored_padding_width(thread, width_value));
        if(!has_native_layout<Bytes>(fill) &&
           !has_native_layout<ByteArray>(fill))
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"fill character must be bytes or bytearray of length 1");
        size_t fill_length;
        uint8_t byte = 0;
        {
            auto view =
                has_native_layout<Bytes>(fill)
                    ? bytes_view(TValue<Bytes>::from_value_assumed(fill))
                    : fill.get_ptr<ByteArray>()->view();
            fill_length = view.size();
            // Only scalars escape the borrow, including when fill aliases self.
            if(fill_length == 1)
                byte = view[0];
        }
        if(fill_length != 1)
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"fill character must be exactly one byte long");
        return pad_bytes<Kind>(thread, TValue<Bytes>::from_value_assumed(self),
                               width, byte);
    }

    [[nodiscard]] static Value native_bytes_zfill(ThreadState *thread,
                                                  Value self, Value width_value)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"zfill"));
        int64_t width = CL_TRY(stored_padding_width(thread, width_value));
        return pad_bytes<PaddingKind::Zero>(
            thread, TValue<Bytes>::from_value_assumed(self), width,
            uint8_t('0'));
    }

    [[nodiscard]] static Value
    native_bytes_splitlines(ThreadState *thread, Value self, Value keepends)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"splitlines"));
        assert(keepends.is_bool());
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        StackRoot<TValue<List>> result(thread,
                                       thread->make_object_value<List>());
        size_t start = 0;
        while(auto piece = next_line<LineBoundaryKind::Binary>(
                  bytes_view(source.value()), start,
                  keepends == Value::True() ? KeepLineEnds::Keep
                                            : KeepLineEnds::Discard))
        {
            if(piece->start == 0 &&
               piece->size == bytes_view(source.value()).size() &&
               thread->class_of_value(self) ==
                   thread->get_machine()->bytes_class())
                result.extract()->append(thread, self);
            else
            {
                StackRoot<TValue<Bytes>> part(
                    thread, copy_bytes_piece(thread, source.value(),
                                             {piece->start, piece->size}));
                result.extract()->append(thread, part.raw_value());
            }
            start = piece->next;
        }
        return result.raw_value();
    }

    [[nodiscard]] static Value native_binary_hex_group(ThreadState *thread,
                                                       Value value)
    {
        if(!is_intlike_value(value))
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"bytes_per_sep must be an integer");
        SmiViewStorage storage;
        int64_t group = CL_TRY(bigint_to_int64(
            thread, intlike_value_bigint_view(value, &storage)));
        if(group < std::numeric_limits<int32_t>::min() ||
           group > std::numeric_limits<int32_t>::max())
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"Python int too large to convert to C int");
        return Value::from_smi(group);
    }

    [[nodiscard]] static Value native_bytes_hex(ThreadState *thread, Value self,
                                                Value sep, Value group)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"hex"));
        return format_binary_hex(
            thread, TValue<Bytes>::from_value_assumed(self), sep,
            static_cast<int32_t>(
                TValue<SMI>::from_value_assumed(group).extract()),
            bytes_view);
    }

    [[nodiscard]] static Value native_bytes_expandtabs(ThreadState *thread,
                                                       Value self,
                                                       Value tabsize_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"expandtabs"));
        int32_t tabsize = CL_TRY(stored_tabsize(thread, tabsize_value));
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        const size_t limit =
            std::min(size_t(value_smi_max),
                     (std::numeric_limits<size_t>::max() - sizeof(Bytes)) /
                         sizeof(uint8_t));
        auto plan = expand_tabs<TabPass::Measure>(bytes_view(source.value()),
                                                  tabsize, limit);
        if(!plan)
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"expanded result exceeds storage limit");

        // CPython reuses the exact empty bytes object; nonempty inputs are
        // copied even when no tab occurs.
        if(source.extract()->count.extract() == 0 &&
           thread->class_of_value(self) == thread->get_machine()->bytes_class())
            return self;
        TValue<Bytes> result = thread->make_object_value<Bytes>(
            TValue<SMI>::from_smi(static_cast<int64_t>(plan->size)));
        // Allocation is complete. Reacquire both payloads before the native
        // fill.
        auto written = expand_tabs<TabPass::Write>(
            bytes_view(source.value()), tabsize, limit,
            std::span<uint8_t>(result.extract()->data, plan->size));
        assert(written && written->size == plan->size);
        (void)written;
        return result.raw_value();
    }

    static Value split_bytes(ThreadState *thread, Value self, Value separator,
                             Value limit, SearchDirection direction)
    {
        int64_t maxsplit = CL_TRY(binary_maxsplit(thread, limit));
        if(!separator.is_none())
        {
            CL_PROPAGATE_EXCEPTION(require_bytes_separator(thread, separator));
        }
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        StackRoot<Value> separator_owner(thread, separator);
        std::vector<BinarySplitPiece> pieces;
        {
            std::optional<std::string_view> sep;
            if(!separator.is_none())
            {
                sep = bytes_split_view(separator_owner.value());
                if(sep->empty())
                    return thread->set_pending_builtin_exception_string(
                        L"ValueError", L"empty separator");
            }
            pieces = scan_binary_split(bytes_split_view(source.raw_value()),
                                       sep, maxsplit, direction);
        }
        StackRoot<TValue<List>> result(thread,
                                       thread->make_object_value<List>());
        for(auto piece: pieces)
        {
            if(piece.start == 0 &&
               piece.size == size_t(source.extract()->count.extract()) &&
               source.extract()->get_shape()->get_class() ==
                   thread->get_machine()->bytes_class())
            {
                result.extract()->append(thread, source.raw_value());
            }
            else
            {
                StackRoot<TValue<Bytes>> part(
                    thread, copy_bytes_piece(thread, source.value(), piece));
                result.extract()->append(thread, part.raw_value());
            }
        }
        return result.raw_value();
    }

    static Value native_bytes_split(ThreadState *thread, Value self,
                                    Value separator, Value maxsplit)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"split"));
        return split_bytes(thread, self, separator, maxsplit,
                           SearchDirection::Forward);
    }

    static Value native_bytes_rsplit(ThreadState *thread, Value self,
                                     Value separator, Value maxsplit)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_receiver(thread, self, L"rsplit"));
        return split_bytes(thread, self, separator, maxsplit,
                           SearchDirection::Reverse);
    }

    static Value partition_bytes(ThreadState *thread, Value self,
                                 Value separator, SearchDirection direction)
    {
        CL_PROPAGATE_EXCEPTION(require_bytes_separator(thread, separator));
        StackRoot<TValue<Bytes>> source(
            thread, TValue<Bytes>::from_value_assumed(self));
        StackRoot<Value> separator_owner(thread, separator);
        size_t found;
        size_t sep_size;
        size_t source_size;
        {
            auto view = bytes_split_view(source.raw_value());
            auto sep = bytes_split_view(separator_owner.value());
            if(sep.empty())
                return thread->set_pending_builtin_exception_string(
                    L"ValueError", L"empty separator");
            source_size = view.size();
            sep_size = sep.size();
            found = sep_size > source_size
                        ? std::string_view::npos
                        : SeparatorSearch<char>(sep, direction)
                              .find(view, 0, source_size);
        }
        StackRoot<TValue<Tuple>> result(thread,
                                        thread->make_object_value<Tuple>(3));
        if(found == std::string_view::npos)
        {
            size_t original = direction == SearchDirection::Forward ? 0 : 2;
            for(size_t idx = 0; idx < 3; ++idx)
            {
                if(idx == original)
                    result.extract()->initialize_item_unchecked(
                        thread, idx, source.raw_value());
                else
                    result.extract()->initialize_item_unchecked(
                        thread, idx,
                        copy_bytes_piece(thread, source.value(), {0, 0})
                            .raw_value());
            }
        }
        else
        {
            result.extract()->initialize_item_unchecked(
                thread, 0,
                copy_bytes_piece(thread, source.value(), {0, found})
                    .raw_value());
            result.extract()->initialize_item_unchecked(
                thread, 1, separator_owner.value());
            result.extract()->initialize_item_unchecked(
                thread, 2,
                copy_bytes_piece(
                    thread, source.value(),
                    {found + sep_size, source_size - found - sep_size})
                    .raw_value());
        }
        return result.raw_value();
    }

    static Value native_bytes_partition(ThreadState *thread, Value self,
                                        Value separator)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"partition"));
        return partition_bytes(thread, self, separator,
                               SearchDirection::Forward);
    }

    static Value native_bytes_rpartition(ThreadState *thread, Value self,
                                         Value separator)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"rpartition"));
        return partition_bytes(thread, self, separator,
                               SearchDirection::Reverse);
    }

    static Value native_bytes_replace(ThreadState *thread, Value self,
                                      Value old_value, Value new_value,
                                      Value count_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_bytes_receiver(thread, self, L"replace"));
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, old_value, L"replace old must be bytes"));
        CL_PROPAGATE_EXCEPTION(require_bytes_argument(
            thread, new_value, L"replace new must be bytes"));
        int64_t max_count = -1;
        CL_PROPAGATE_EXCEPTION(require_smi_argument(
            thread, count_value, L"replace count must be an integer",
            max_count));
        return self.get_ptr<Bytes>()
            ->replace(thread, old_value.get_ptr<Bytes>(),
                      new_value.get_ptr<Bytes>(), max_count)
            .raw_value();
    }

    Value Bytes::byte_at(ThreadState *thread, int64_t py_idx) const
    {
        int64_t length = count.extract();
        int64_t normalized = py_idx;
        if(normalized < 0)
        {
            normalized += length;
        }
        if(normalized < 0 || normalized >= length)
        {
            return thread->set_pending_builtin_exception_string(
                L"IndexError", L"index out of range");
        }
        return Value::from_smi(data[static_cast<size_t>(normalized)]);
    }

    TValue<Bytes> Bytes::get_slice(ThreadState *thread,
                                   const NormalizedNonstridedSlice &slice) const
    {
        return thread->make_object_value<Bytes>(
            std::span<const uint8_t>(&data[static_cast<size_t>(slice.start)],
                                     slice.selected_sequence_length));
    }

    TValue<Bytes> Bytes::get_slice(ThreadState *thread,
                                   const NormalizedGeneralSlice &slice) const
    {
        TValue<Bytes> result =
            thread->make_object_value<Bytes>(TValue<SMI>::from_smi(
                static_cast<int64_t>(slice.selected_sequence_length)));
        int64_t read_idx = slice.start;
        for(size_t write_idx = 0; write_idx < slice.selected_sequence_length;
            ++write_idx)
        {
            result.extract()->data[write_idx] =
                data[static_cast<size_t>(read_idx)];
            read_idx += slice.step;
        }
        return result;
    }

    TValue<Bytes> Bytes::concat(ThreadState *thread, const Bytes *other) const
    {
        std::vector<uint8_t> result;
        result.reserve(size_t(count.extract()) +
                       size_t(other->count.extract()));
        result.insert(result.end(), data, data + size_t(count.extract()));
        result.insert(result.end(), other->data,
                      other->data + size_t(other->count.extract()));
        return thread->make_object_value<Bytes>(
            std::span<const uint8_t>(result));
    }

    bool Bytes::startswith(const Bytes *prefix) const
    {
        return startswith(prefix, 0, size_t(count.extract()));
    }

    bool Bytes::startswith(const Bytes *prefix, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return false;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> prefix_view(prefix->data,
                                             size_t(prefix->count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        return range.size() >= prefix_view.size() &&
               std::equal(prefix_view.begin(), prefix_view.end(),
                          range.begin());
    }

    bool Bytes::endswith(const Bytes *suffix) const
    {
        return endswith(suffix, 0, size_t(count.extract()));
    }

    bool Bytes::endswith(const Bytes *suffix, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return false;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> suffix_view(suffix->data,
                                             size_t(suffix->count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        return range.size() >= suffix_view.size() &&
               std::equal(suffix_view.begin(), suffix_view.end(),
                          range.end() - suffix_view.size());
    }

    int64_t Bytes::find(const Bytes *needle) const
    {
        return find(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::find(const Bytes *needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> needle_view(needle->data,
                                             size_t(needle->count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        if(needle_view.empty())
        {
            return static_cast<int64_t>(start);
        }
        auto found = std::search(range.begin(), range.end(),
                                 needle_view.begin(), needle_view.end());
        if(found == range.end())
        {
            return -1;
        }
        return static_cast<int64_t>(start + (found - range.begin()));
    }

    int64_t Bytes::find_byte(uint8_t needle) const
    {
        return find_byte(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::find_byte(uint8_t needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        auto found = std::find(range.begin(), range.end(), needle);
        if(found == range.end())
        {
            return -1;
        }
        return static_cast<int64_t>(start + (found - range.begin()));
    }

    int64_t Bytes::rfind(const Bytes *needle) const
    {
        return rfind(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::rfind(const Bytes *needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> needle_view(needle->data,
                                             size_t(needle->count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        if(needle_view.empty())
        {
            return static_cast<int64_t>(end);
        }
        if(needle_view.size() > range.size())
        {
            return -1;
        }
        size_t pos = range.size() - needle_view.size();
        while(true)
        {
            if(std::equal(needle_view.begin(), needle_view.end(),
                          range.begin() + static_cast<ptrdiff_t>(pos)))
            {
                return static_cast<int64_t>(start + pos);
            }
            if(pos == 0)
            {
                break;
            }
            --pos;
        }
        return -1;
    }

    int64_t Bytes::rfind_byte(uint8_t needle) const
    {
        return rfind_byte(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::rfind_byte(uint8_t needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        auto found = std::find(range.rbegin(), range.rend(), needle);
        if(found == range.rend())
        {
            return -1;
        }
        return static_cast<int64_t>(
            start +
            (range.size() - 1 - static_cast<size_t>(found - range.rbegin())));
    }

    Value Bytes::index(ThreadState *thread, const Bytes *needle) const
    {
        return index(thread, needle, 0, size_t(count.extract()));
    }

    Value Bytes::index(ThreadState *thread, const Bytes *needle, size_t start,
                       size_t end) const
    {
        int64_t found = find(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"subsection not found");
        }
        return Value::from_smi(found);
    }

    Value Bytes::index_byte(ThreadState *thread, uint8_t needle) const
    {
        return index_byte(thread, needle, 0, size_t(count.extract()));
    }

    Value Bytes::index_byte(ThreadState *thread, uint8_t needle, size_t start,
                            size_t end) const
    {
        int64_t found = find_byte(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"subsection not found");
        }
        return Value::from_smi(found);
    }

    Value Bytes::rindex(ThreadState *thread, const Bytes *needle) const
    {
        return rindex(thread, needle, 0, size_t(count.extract()));
    }

    Value Bytes::rindex(ThreadState *thread, const Bytes *needle, size_t start,
                        size_t end) const
    {
        int64_t found = rfind(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"subsection not found");
        }
        return Value::from_smi(found);
    }

    Value Bytes::rindex_byte(ThreadState *thread, uint8_t needle) const
    {
        return rindex_byte(thread, needle, 0, size_t(count.extract()));
    }

    Value Bytes::rindex_byte(ThreadState *thread, uint8_t needle, size_t start,
                             size_t end) const
    {
        int64_t found = rfind_byte(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"subsection not found");
        }
        return Value::from_smi(found);
    }

    int64_t Bytes::count_subsequence(const Bytes *needle) const
    {
        return count_subsequence(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::count_subsequence(const Bytes *needle, size_t start,
                                     size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return 0;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> needle_view(needle->data,
                                             size_t(needle->count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        if(needle_view.empty())
        {
            return static_cast<int64_t>(range.size() + 1);
        }
        int64_t result = 0;
        auto pos = range.begin();
        while(pos != range.end())
        {
            auto found = std::search(pos, range.end(), needle_view.begin(),
                                     needle_view.end());
            if(found == range.end())
            {
                break;
            }
            ++result;
            pos = found + needle_view.size();
        }
        return result;
    }

    int64_t Bytes::count_byte(uint8_t needle) const
    {
        return count_byte(needle, 0, size_t(count.extract()));
    }

    int64_t Bytes::count_byte(uint8_t needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return 0;
        }
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> range = str.subspan(start, end - start);
        return static_cast<int64_t>(
            std::count(range.begin(), range.end(), needle));
    }

    bool Bytes::contains_byte(uint8_t needle) const
    {
        std::span<const uint8_t> str(data, size_t(count.extract()));
        return std::find(str.begin(), str.end(), needle) != str.end();
    }

    TValue<Bytes> Bytes::removeprefix(ThreadState *thread,
                                      const Bytes *prefix) const
    {
        std::span<const uint8_t> str(data, size_t(count.extract()));
        if(startswith(prefix))
        {
            size_t prefix_len = size_t(prefix->count.extract());
            return thread->make_object_value<Bytes>(str.subspan(prefix_len));
        }
        return thread->make_object_value<Bytes>(str);
    }

    TValue<Bytes> Bytes::removesuffix(ThreadState *thread,
                                      const Bytes *suffix) const
    {
        std::span<const uint8_t> str(data, size_t(count.extract()));
        if(endswith(suffix))
        {
            size_t suffix_len = size_t(suffix->count.extract());
            return thread->make_object_value<Bytes>(
                str.subspan(0, str.size() - suffix_len));
        }
        return thread->make_object_value<Bytes>(str);
    }

    TValue<Bytes> Bytes::replace(ThreadState *thread, const Bytes *old,
                                 const Bytes *replacement,
                                 int64_t max_count) const
    {
        std::span<const uint8_t> str(data, size_t(count.extract()));
        std::span<const uint8_t> old_view(old->data,
                                          size_t(old->count.extract()));
        std::span<const uint8_t> replacement_view(
            replacement->data, size_t(replacement->count.extract()));
        if(max_count == 0)
        {
            return thread->make_object_value<Bytes>(str);
        }

        std::vector<uint8_t> result;
        if(old_view.empty())
        {
            int64_t replacements = 0;
            if(max_count < 0 || replacements < max_count)
            {
                result.insert(result.end(), replacement_view.begin(),
                              replacement_view.end());
                ++replacements;
            }
            for(uint8_t byte: str)
            {
                result.push_back(byte);
                if(max_count < 0 || replacements < max_count)
                {
                    result.insert(result.end(), replacement_view.begin(),
                                  replacement_view.end());
                    ++replacements;
                }
            }
            return thread->make_object_value<Bytes>(
                std::span<const uint8_t>(result));
        }

        auto pos = str.begin();
        int64_t replacements = 0;
        while(pos != str.end())
        {
            if(max_count >= 0 && replacements == max_count)
            {
                result.insert(result.end(), pos, str.end());
                break;
            }
            auto found =
                std::search(pos, str.end(), old_view.begin(), old_view.end());
            if(found == str.end())
            {
                result.insert(result.end(), pos, str.end());
                break;
            }
            result.insert(result.end(), pos, found);
            result.insert(result.end(), replacement_view.begin(),
                          replacement_view.end());
            pos = found + old_view.size();
            ++replacements;
        }
        return thread->make_object_value<Bytes>(
            std::span<const uint8_t>(result));
    }

    std::span<const uint8_t> bytes_view(TValue<Bytes> value)
    {
        Bytes *bytes = value.extract();
        return std::span<const uint8_t>(bytes->data,
                                        size_t(bytes->count.extract()));
    }

    uint64_t bytes_hash(TValue<Bytes> value)
    {
        uint64_t hash = 5381;
        for(uint8_t byte: bytes_view(value))
        {
            hash = hash * 33 + byte;
        }
        return hash;
    }

    TValue<SMI> bytes_hash_normalized(TValue<Bytes> value)
    {
        return canonicalize_nonnegative_raw_hash(bytes_hash(value));
    }

    bool bytes_eq(TValue<Bytes> left, TValue<Bytes> right)
    {
        if(left.raw_value() == right.raw_value())
        {
            return true;
        }
        std::span<const uint8_t> left_view = bytes_view(left);
        std::span<const uint8_t> right_view = bytes_view(right);
        return left_view.size() == right_view.size() &&
               std::equal(left_view.begin(), left_view.end(),
                          right_view.begin());
    }

    int bytes_compare(TValue<Bytes> left, TValue<Bytes> right)
    {
        if(left.raw_value() == right.raw_value())
        {
            return 0;
        }
        std::span<const uint8_t> left_view = bytes_view(left);
        std::span<const uint8_t> right_view = bytes_view(right);
        auto result = std::lexicographical_compare_three_way(
            left_view.begin(), left_view.end(), right_view.begin(),
            right_view.end());
        if(result < 0)
        {
            return -1;
        }
        if(result > 0)
        {
            return 1;
        }
        return 0;
    }

    static void append_hex_byte(StringBuilder &builder, uint8_t byte)
    {
        static constexpr wchar_t digits[] = L"0123456789abcdef";
        builder.append_c_str(L"\\x");
        builder.append_char(digits[byte >> 4]);
        builder.append_char(digits[byte & 0x0f]);
    }

    TValue<String> bytes_repr(ThreadState *thread, TValue<Bytes> value)
    {
        StringBuilder builder;
        builder.append_c_str(L"b'");
        for(uint8_t byte: bytes_view(value))
        {
            switch(byte)
            {
                case '\\':
                    builder.append_c_str(L"\\\\");
                    break;
                case '\'':
                    builder.append_c_str(L"\\'");
                    break;
                case '\t':
                    builder.append_c_str(L"\\t");
                    break;
                case '\n':
                    builder.append_c_str(L"\\n");
                    break;
                case '\r':
                    builder.append_c_str(L"\\r");
                    break;
                default:
                    if(byte >= 0x20 && byte <= 0x7e)
                    {
                        builder.append_char(static_cast<wchar_t>(byte));
                    }
                    else
                    {
                        append_hex_byte(builder, byte);
                    }
                    break;
            }
        }
        builder.append_char(L'\'');
        return TValue<String>::from_value_assumed(builder.finish(thread));
    }

    [[nodiscard]] static Value native_bytes_iter(ThreadState *thread,
                                                 Value self)
    {
        auto source = CL_TRY(TValue<Bytes>::from_value_or_raise(
            thread, self, L"TypeError",
            L"bytes.__iter__ expects a bytes receiver"));
        return thread->make_object_value<BytesIterator>(source).raw_value();
    }

    [[nodiscard]] static Value bytes_iterator_iter(ThreadState *thread,
                                                   Value self)
    {
        (void)CL_TRY(TValue<BytesIterator>::from_value_or_raise(
            thread, self, L"TypeError", L"expected bytes_iterator receiver"));
        return self;
    }

    [[nodiscard]] static Value bytes_iterator_next(ThreadState *thread,
                                                   Value self)
    {
        auto iterator = CL_TRY(TValue<BytesIterator>::from_value_or_raise(
            thread, self, L"TypeError", L"expected bytes_iterator receiver"));
        if(!iterator.extract()->source.value())
            return thread->set_pending_stop_iteration_no_value();
        auto source = iterator.extract()->source.value().value();
        int64_t pos = iterator.extract()->index.extract();
        if(pos >= source.extract()->count.extract())
        {
            iterator.extract()->source = Optional<TValue<Bytes>>::none();
            return thread->set_pending_stop_iteration_no_value();
        }
        // Bytes lengths fit SMI, so advancing a valid position cannot overflow.
        iterator.extract()->index = TValue<SMI>::from_smi(pos + 1);
        return Value::from_smi(
            source.extract()->data[static_cast<size_t>(pos)]);
    }

    BuiltinClassDefinition make_bytes_iterator_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId layouts[] = {
            NativeLayoutId::BytesIterator};
        auto cls = ClassObject::make_builtin_class<BytesIterator>(
            vm, vm->get_or_create_interned_string_value(L"bytes_iterator"), 0,
            nullptr, 0, vm->object_class(), SubclassPolicy::Disallowed);
        const BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__iter__", bytes_iterator_iter),
            builtin_intrinsic_method(L"__next__", bytes_iterator_next),
        };
        unwrap_bootstrap_expected(vm,
                                  install_builtin_intrinsic_methods(
                                      vm, cls, methods, std::size(methods)),
                                  "installing intrinsic methods");
        return builtin_class_definition(cls, layouts,
                                        BuiltinsVisibility::Internal);
    }

    BuiltinClassDefinition make_bytes_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::Bytes};
        ClassObject *cls = ClassObject::make_builtin_class<Bytes>(
            vm, vm->get_or_create_interned_string_value(L"bytes"), 0, nullptr,
            0, vm->object_class(), SubclassPolicy::Allowed,
            immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    void install_bytes_class_methods(VirtualMachine *vm)
    {
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> bytes_new_defaults(
            thread, thread->make_object_value<Tuple>(1));
        bytes_new_defaults.extract()->initialize_item_unchecked(
            thread, 0,
            thread->make_object_value<Bytes>(std::span<const uint8_t>{})
                .raw_value());
        StackRoot<TValue<Tuple>> bytes_start_end_defaults(
            thread, thread->make_object_value<Tuple>(2));
        bytes_start_end_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::None());
        bytes_start_end_defaults.extract()->initialize_item_unchecked(
            thread, 1, Value::None());
        StackRoot<TValue<Tuple>> bytes_replace_defaults(
            thread, thread->make_object_value<Tuple>(1));
        bytes_replace_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::from_smi(-1));
        StackRoot<TValue<Tuple>> bytes_split_defaults(
            thread, thread->make_object_value<Tuple>(2));
        bytes_split_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::None());
        bytes_split_defaults.extract()->initialize_item_unchecked(
            thread, 1, Value::from_smi(-1));
        static constexpr const wchar_t *split_names[] = {L"sep", L"maxsplit"};
        static constexpr const wchar_t *prefix_start_end_names[] = {
            L"prefix", L"start", L"end"};
        static constexpr const wchar_t *suffix_start_end_names[] = {
            L"suffix", L"start", L"end"};
        static constexpr const wchar_t *sub_start_end_names[] = {
            L"sub", L"start", L"end"};
        static constexpr const wchar_t *prefix_names[] = {L"prefix"};
        static constexpr const wchar_t *suffix_names[] = {L"suffix"};
        static constexpr const wchar_t *replace_names[] = {L"old", L"new",
                                                           L"count"};
        StackRoot<TValue<Tuple>> strip_defaults(
            thread, thread->make_object_value<Tuple>(1));
        strip_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                            Value::None());
        StackRoot<TValue<Tuple>> tab_defaults(
            thread, thread->make_object_value<Tuple>(1));
        tab_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                          Value::from_smi(8));
        static constexpr const wchar_t *tab_names[] = {L"tabsize"};
        StackRoot<TValue<Tuple>> padding_defaults(
            thread, thread->make_object_value<Tuple>(1));
        TValue<Bytes> space =
            thread->make_object_value<Bytes>(TValue<SMI>::from_smi(1));
        space.extract()->data[0] = ' ';
        padding_defaults.extract()->initialize_item_unchecked(
            thread, 0, space.raw_value());
        BuiltinIntrinsicMethod methods[] = {
            with_defaults(
                builtin_intrinsic_method(
                    L"ljust", native_bytes_justify<PaddingKind::Left>),
                padding_defaults.value()),
            with_defaults(
                builtin_intrinsic_method(
                    L"rjust", native_bytes_justify<PaddingKind::Right>),
                padding_defaults.value()),
            with_defaults(
                builtin_intrinsic_method(
                    L"center", native_bytes_justify<PaddingKind::Center>),
                padding_defaults.value()),
            builtin_intrinsic_method(L"zfill", native_bytes_zfill),
            with_defaults(builtin_intrinsic_method(
                              L"strip", native_bytes_strip<StripMode::Both>),
                          strip_defaults.value()),
            with_defaults(builtin_intrinsic_method(
                              L"lstrip", native_bytes_strip<StripMode::Left>),
                          strip_defaults.value()),
            with_defaults(builtin_intrinsic_method(
                              L"rstrip", native_bytes_strip<StripMode::Right>),
                          strip_defaults.value()),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(L"expandtabs",
                                                       native_bytes_expandtabs),
                              tab_defaults.value()),
                tab_names, 1, 1),
            builtin_intrinsic_method(L"__iter__", native_bytes_iter),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(L"split", native_bytes_split),
                    bytes_split_defaults.value()),
                split_names, 2, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(L"rsplit", native_bytes_rsplit),
                    bytes_split_defaults.value()),
                split_names, 2, 1),
            builtin_intrinsic_method(L"lower", native_case<BinaryCase::Lower>),
            builtin_intrinsic_method(L"upper", native_case<BinaryCase::Upper>),
            builtin_intrinsic_method(L"swapcase",
                                     native_case<BinaryCase::Swapcase>),
            builtin_intrinsic_method(L"capitalize",
                                     native_case<BinaryCase::Capitalize>),
            builtin_intrinsic_method(L"title", native_case<BinaryCase::Title>),
            builtin_intrinsic_method(L"partition", native_bytes_partition),
            builtin_intrinsic_method(L"rpartition", native_bytes_rpartition),
            with_defaults(builtin_intrinsic_method(L"__new__", native_bytes_new,
                                                   L"Create a bytes object."),
                          bytes_new_defaults.value()),
            builtin_intrinsic_method(L"__str__", native_bytes_repr,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_bytes_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__len__", native_bytes_len,
                                     L"Return len(self)."),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__hash__", native_bytes_hash,
                                         L"Return hash(self)."),
                resolve_trusted_bytes_hash_handler),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__add__", native_bytes_add,
                                         L"Return self + value."),
                resolve_trusted_bytes_bytes_resolver<BytesAddOperator,
                                                     BytesAddOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__eq__", native_bytes_compare_operator<BytesEqOperator>,
                    L"Return self == value."),
                resolve_trusted_bytes_bytes_resolver<BytesEqOperator,
                                                     BytesEqOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__ne__", native_bytes_compare_operator<BytesNeOperator>,
                    L"Return self != value."),
                resolve_trusted_bytes_bytes_resolver<BytesNeOperator,
                                                     BytesNeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__lt__", native_bytes_compare_operator<BytesLtOperator>,
                    L"Return self < value."),
                resolve_trusted_bytes_bytes_resolver<BytesLtOperator,
                                                     BytesGtOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__le__", native_bytes_compare_operator<BytesLeOperator>,
                    L"Return self <= value."),
                resolve_trusted_bytes_bytes_resolver<BytesLeOperator,
                                                     BytesGeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__gt__", native_bytes_compare_operator<BytesGtOperator>,
                    L"Return self > value."),
                resolve_trusted_bytes_bytes_resolver<BytesGtOperator,
                                                     BytesLtOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__ge__", native_bytes_compare_operator<BytesGeOperator>,
                    L"Return self >= value."),
                resolve_trusted_bytes_bytes_resolver<BytesGeOperator,
                                                     BytesLeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__getitem__", native_bytes_getitem,
                                         L"Return self[index]."),
                resolve_trusted_bytes_getitem_handler),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__contains__", native_bytes_contains,
                                         L"Return whether needle is in self."),
                resolve_trusted_bytes_contains_handler),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(
                        L"startswith",
                        native_bytes_tailmatch<TailMatch::Prefix>,
                        L"Return whether self starts with any given prefix."),
                    bytes_start_end_defaults.value()),
                prefix_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(
                        L"endswith", native_bytes_tailmatch<TailMatch::Suffix>,
                        L"Return whether self ends with any given suffix."),
                    bytes_start_end_defaults.value()),
                suffix_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"find", native_bytes_find,
                                  L"Return first subsequence index or -1."),
                              bytes_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"rfind", native_bytes_rfind,
                                  L"Return last subsequence index or -1."),
                              bytes_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"index", native_bytes_index,
                                  L"Return first subsequence index."),
                              bytes_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(L"rindex", native_bytes_rindex,
                                             L"Return last subsequence index."),
                    bytes_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"count", native_bytes_count,
                                  L"Return number of subsequence occurrences."),
                              bytes_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"removeprefix",
                                         native_bytes_removeprefix,
                                         L"Return a copy with prefix removed."),
                prefix_names, 1, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"removesuffix",
                                         native_bytes_removesuffix,
                                         L"Return a copy with suffix removed."),
                suffix_names, 1, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"replace", native_bytes_replace,
                                  L"Return a copy with replacements."),
                              bytes_replace_defaults.value()),
                replace_names, 3, 1),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->bytes_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    void install_bytes_helpers(VirtualMachine *vm, ModuleObject *module)
    {
        BuiltinIntrinsicMethod helpers[] = {
            builtin_intrinsic_method(L"_clover_bytes_splitlines_impl",
                                     native_bytes_splitlines),
            builtin_intrinsic_method(L"_clover_binary_hex_group",
                                     native_binary_hex_group),
            builtin_intrinsic_method(L"_clover_bytes_hex_impl",
                                     native_bytes_hex),
            builtin_intrinsic_method(L"_clover_bytes_join_sequence",
                                     native_bytes_join_sequence),
            builtin_intrinsic_method(L"_clover_bytes_join_finish",
                                     native_bytes_join_finish)};
        for(const auto &helper: helpers)
        {
            auto function = unwrap_bootstrap_expected(
                vm, make_intrinsic_function(vm, helper),
                "creating bytes helper");
            unwrap_bootstrap_expected(
                vm,
                module->set_own_property(
                    vm->get_default_thread(),
                    vm->get_or_create_interned_string_value(helper.name),
                    function.raw_value()),
                "installing bytes helper");
        }
    }

    void install_bytes_python_methods(VirtualMachine *vm, ModuleObject *module)
    {
        const wchar_t *names[] = {L"join", L"splitlines", L"hex"};
        const wchar_t *helpers[] = {L"_clover_bytes_join",
                                    L"_clover_bytes_splitlines",
                                    L"_clover_bytes_hex"};
        for(size_t n = 0; n < std::size(names); ++n)
        {
            Value function = module->get_own_property(
                vm->get_or_create_interned_string_value(helpers[n]));
            if(!has_native_layout<Function>(function))
                fatal("missing bytes Python method");
            bool stored = vm->bytes_class()->define_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(names[n]), function,
                descriptor_flag(DescriptorFlag::ReadOnly) |
                    descriptor_flag(DescriptorFlag::StableSlot));
            assert(stored);
            (void)stored;
        }
    }
}  // namespace cl
