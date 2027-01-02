#include "builtin_types/int.h"

#include "builtin_types/int_base_format.h"

#include "builtin_types/bytearray.h"
#include "builtin_types/bytes.h"
#include "builtin_types/float.h"
#include "builtin_types/hash.h"
#include "builtin_types/module_object.h"
#include "builtin_types/num_parse.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_method.h"
#include "object_model/class_object.h"
#include "object_model/native_function.h"
#include "object_model/value.h"
#include "runtime/exception_propagation.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>

namespace cl
{
    static constexpr int64_t int64_value_bits =
        std::numeric_limits<int64_t>::digits;
    static constexpr int64_t int64_storage_bits =
        std::numeric_limits<uint64_t>::digits;

    static int64_t count_left_shift_headroom_bits(int64_t value)
    {
        uint64_t signless_bits = value < 0 ? ~static_cast<uint64_t>(value)
                                           : static_cast<uint64_t>(value);
        return static_cast<int64_t>(std::countl_zero(signless_bits) - 1);
    }

    static bool is_smi_or_bool_value(Value value)
    {
        return (value.as.integer & value_not_smi_or_boolean_mask) == 0;
    }

    static int64_t smi_or_bool_as_int(Value value)
    {
        assert(is_smi_or_bool_value(value));
        Value integer_value;
        integer_value.as.integer =
            value.as.integer & value_boolean_to_integer_mask;
        return integer_value.get_smi();
    }

    bool is_intlike_value(Value value)
    {
        return is_smi_or_bool_value(value) || has_native_layout<BigInt>(value);
    }

    Expected<int64_t> validate_length_result(ThreadState *thread, Value value)
    {
        int64_t length;
        if(is_smi_or_bool_value(value))
        {
            length = smi_or_bool_as_int(value);
        }
        else if(has_native_layout<BigInt>(value))
        {
            ConstBigIntView view = value.get_ptr<BigInt>()->view();
            if(view.signum < 0)
            {
                return Expected<int64_t>::raise_exception(
                    thread, L"ValueError", L"__len__() should return >= 0");
            }
            length = CL_TRY(bigint_to_int64(thread, view));
        }
        else
        {
            return Expected<int64_t>::raise_exception(
                thread, L"TypeError", L"__len__() should return an integer");
        }
        if(length < 0)
        {
            return Expected<int64_t>::raise_exception(
                thread, L"ValueError", L"__len__() should return >= 0");
        }
        if(length > std::numeric_limits<ptrdiff_t>::max())
        {
            return Expected<int64_t>::raise_exception(
                thread, L"OverflowError",
                L"cannot fit length into an index-sized integer");
        }
        return Expected<int64_t>::ok(length);
    }

    bool is_exact_int_value(Value value)
    {
        return value.is_smi() || has_native_layout<BigInt>(value);
    }

    NOINLINE Expected<TValue<SMI>>
    try_intlike_value_to_smi_slow(ThreadState *thread, Value value,
                                  const wchar_t *type_error_message)
    {
        if(value.is_bool())
        {
            return Expected<TValue<SMI>>::ok(
                TValue<SMI>::from_smi(smi_or_bool_as_int(value)));
        }
        if(has_native_layout<BigInt>(value))
        {
            return bigint_to_smi(thread, value.get_ptr<BigInt>()->view());
        }
        return Expected<TValue<SMI>>::raise_exception(thread, L"TypeError",
                                                      type_error_message);
    }

    Expected<IntToSmiStatus> try_exact_int_value_to_smi(ThreadState *thread,
                                                        Value value,
                                                        TValue<SMI> *out)
    {
        if(value.is_smi())
        {
            *out = TValue<SMI>::from_smi(value.get_smi());
            return Expected<IntToSmiStatus>::ok(IntToSmiStatus::Converted);
        }
        if(has_native_layout<BigInt>(value))
        {
            Expected<TValue<SMI>> smi =
                bigint_to_smi(thread, value.get_ptr<BigInt>()->view());
            if(smi.has_exception())
            {
                return Expected<IntToSmiStatus>::propagate_exception(thread);
            }
            *out = smi.value();
            return Expected<IntToSmiStatus>::ok(IntToSmiStatus::Converted);
        }
        return Expected<IntToSmiStatus>::ok(IntToSmiStatus::NotInt);
    }

    ConstBigIntView intlike_value_bigint_view(Value value,
                                              SmiViewStorage *smi_storage)
    {
        if(is_smi_or_bool_value(value))
        {
            return smi_bigint_view(smi_or_bool_as_int(value), smi_storage);
        }
        assert(has_native_layout<BigInt>(value));
        return value.get_ptr<BigInt>()->view();
    }

    ConstBigIntView exact_int_value_bigint_view(Value value,
                                                SmiViewStorage *smi_storage)
    {
        if(value.is_smi())
        {
            return smi_bigint_view(value.get_smi(), smi_storage);
        }
        assert(has_native_layout<BigInt>(value));
        return value.get_ptr<BigInt>()->view();
    }

    static Value parse_int_string(ThreadState *thread, TValue<String> string)
    {
        String *str = string.extract();
        Expected<Value> result = parse_int_string_view(
            thread, std::wstring_view(str->data, size_t(str->count.extract())));
        if(result.has_exception())
        {
            return Value::exception_marker();
        }
        return result.value();
    }

    [[nodiscard]] NOINLINE static Value
    int_conversion_type_error(ThreadState *thread, Value obj)
    {
        TValue<String> name = thread->class_of_value(obj)->get_name();
        std::wstring message = L"int() argument must be a string, a bytes-like "
                               L"object or a real number, not '";
        message.append(string_view(name));
        message += L"'";
        return thread->set_pending_builtin_exception_string(L"TypeError",
                                                            message.c_str());
    }

    [[nodiscard]] static Value convert_to_exact_int(ThreadState *thread,
                                                    Value obj)
    {
        if((obj.as.integer & value_not_smi_or_boolean_mask) == 0)
        {
            Value result;
            result.as.integer = obj.as.integer & value_boolean_to_integer_mask;
            return result;
        }

        if(has_native_layout<BigInt>(obj))
        {
            BigInt *integer = obj.get_ptr<BigInt>();
            if(integer->get_shape()->get_class() ==
               thread->get_machine()->int_class())
            {
                return obj;
            }
            return CL_TRY(finalize_bigint(thread, integer->view()));
        }

        if(has_native_layout<Float>(obj))
        {
            return CL_TRY(
                int_value_from_double(thread, obj.get_ptr<Float>()->value()));
        }
        if(has_native_layout<String>(obj))
        {
            return parse_int_string(thread,
                                    TValue<String>::from_value_assumed(obj));
        }
        if(has_native_layout<Bytes>(obj))
        {
            auto bytes = bytes_view(TValue<Bytes>::from_value_assumed(obj));
            return CL_TRY(parse_int_string_view(
                thread,
                std::string_view(reinterpret_cast<const char *>(bytes.data()),
                                 bytes.size())));
        }

        return int_conversion_type_error(thread, obj);
    }

    [[nodiscard]] NOINLINE static Value
    int_new_subclass_slow(ThreadState *thread, Value cls_value, Value obj)
    {
        VirtualMachine *vm = thread->get_machine();
        if(!has_native_layout<ClassObject>(cls_value))
        {
            TValue<String> name = thread->class_of_value(cls_value)->get_name();
            std::wstring message = L"int.__new__(X): X is not a type object (";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message += L")";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        TValue<ClassObject> cls =
            TValue<ClassObject>::from_value_assumed(cls_value);
        if(!is_subclass_of(cls.extract(), vm->int_class()))
        {
            TValue<String> name = cls.extract()->get_name();
            std::wstring class_name(name.extract()->data,
                                    size_t(name.extract()->count.extract()));
            std::wstring message = L"int.__new__(" + class_name + L"): " +
                                   class_name + L" is not a subtype of int";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        if(cls.extract()->instance_native_layout_id() != NativeLayoutId::BigInt)
        {
            TValue<String> name = cls.extract()->get_name();
            std::wstring class_name(name.extract()->data,
                                    size_t(name.extract()->count.extract()));
            std::wstring message = L"int.__new__(" + class_name +
                                   L") is not safe, use " + class_name +
                                   L".__new__()";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        Value converted_value = convert_to_exact_int(thread, obj);
        CL_PROPAGATE_EXCEPTION(converted_value);
        StackRoot<Value> converted(thread, converted_value);
        SmiViewStorage storage;
        ConstBigIntView view =
            intlike_value_bigint_view(converted.value(), &storage);
        return make_heap_bigint(thread, cls, view).raw_value();
    }

    [[nodiscard]] static Value native_int_new(ThreadState *thread,
                                              Value cls_value, Value obj)
    {
        if(cls_value == Value::from_oop(thread->get_machine()->int_class()))
        {
            return convert_to_exact_int(thread, obj);
        }
        return int_new_subclass_slow(thread, cls_value, obj);
    }

    template <unsigned DigitBits, typename Integer, typename Buffer>
    [[nodiscard]] static Value make_int_base_string(ThreadState *thread,
                                                    const Integer &input)
    {
        Buffer output;
        std::wstring_view text =
            CL_TRY(int_format_detail::format_power_of_two<DigitBits>(
                thread, input, output));
        return thread->make_object_value<String>(text).raw_value();
    }

    template <unsigned DigitBits>
    Value int_to_base_string(ThreadState *thread, Value value)
    {
        using namespace int_format_detail;
        if(is_smi_or_bool_value(value))
        {
            return make_int_base_string<
                DigitBits, SmiMagnitude,
                FixedBuffer<max_smi_result_chars<DigitBits>>>(
                thread, SmiMagnitude(smi_or_bool_as_int(value)));
        }
        if(has_native_layout<BigInt>(value))
        {
            return make_int_base_string<DigitBits, BigIntMagnitude,
                                        GrowableBuffer>(
                thread, BigIntMagnitude(native_cast<BigInt>(value)->view()));
        }
        std::wstring message = L"'";
        message.append(string_view(thread->class_of_value(value)->get_name()));
        message += L"' object cannot be interpreted as an integer";
        return thread->set_pending_builtin_exception_string(L"TypeError",
                                                            message.c_str());
    }

    template Value int_to_base_string<1>(ThreadState *, Value);
    template Value int_to_base_string<3>(ThreadState *, Value);
    template Value int_to_base_string<4>(ThreadState *, Value);

    static Value native_int_str(ThreadState *thread, Value self)
    {
        if(self.is_smi())
        {
            return thread
                ->make_object_value<String>(std::to_wstring(self.get_smi()))
                .raw_value();
        }
        if(has_native_layout<BigInt>(self))
        {
            BigInt *bigint = native_cast<BigInt>(self);
            return thread
                ->make_object_value<String>(
                    bigint_to_decimal_string(bigint->view()))
                .raw_value();
        }

        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"int.__str__ expects an int receiver");
    }

    [[nodiscard]] static Value native_int_int(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__int__ expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_index(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__index__ expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_trunc(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__trunc__ expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_floor(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__floor__ expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_ceil(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__ceil__ expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_round(ThreadState *thread, Value self,
                                                Value ndigits)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__round__ expects an int receiver");
        }
        if(ndigits.is_none())
        {
            return convert_to_exact_int(thread, self);
        }
        if(!is_intlike_value(ndigits))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"ndigits must be an integer");
        }

        SmiViewStorage precision_storage;
        ConstBigIntView precision =
            intlike_value_bigint_view(ndigits, &precision_storage);
        if(precision.signum >= 0)
        {
            return convert_to_exact_int(thread, self);
        }
        SmiViewStorage number_storage;
        size_t number_bits = bigint_abs_bit_length(
            intlike_value_bigint_view(self, &number_storage));
        // For k > floor(bit_length / 3), 10**k > 2**(3*k) > 2*abs(self).
        // Compare before taking the magnitude of an arbitrary-size precision.
        if(precision.n_digits > sizeof(uint64_t) / sizeof(digit_t))
        {
            return Value::from_smi(0);
        }
        precision.signum = 1;
        uint64_t exponent = CL_TRY(bigint_to_uint64(thread, precision));
        if(exponent > number_bits / 3)
        {
            return Value::from_smi(0);
        }

        StackRoot<> receiver(thread, self);
        StackRoot<> power(thread, CL_TRY(bigint_pow10(thread, exponent)));
        SmiViewStorage power_storage;
        Value quotient = CL_TRY(bigint_nearest_quotient(
            thread,
            intlike_value_bigint_view(receiver.value(), &number_storage),
            exact_int_value_bigint_view(power.value(), &power_storage)));
        SmiViewStorage quotient_storage;
        return CL_TRY(bigint_mul(
            thread, exact_int_value_bigint_view(quotient, &quotient_storage),
            exact_int_value_bigint_view(power.value(), &power_storage)));
    }

    [[nodiscard]] static Value native_int_conjugate(ThreadState *thread,
                                                    Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.conjugate expects an int receiver");
        }
        return convert_to_exact_int(thread, self);
    }

    [[nodiscard]] static Value native_int_is_integer(ThreadState *thread,
                                                     Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.is_integer expects an int receiver");
        }
        return Value::True();
    }

    [[nodiscard]] static Value native_int_bit_length(ThreadState *thread,
                                                     Value self)
    {
        if(is_smi_or_bool_value(self))
        {
            int64_t value = smi_or_bool_as_int(self);
            uint64_t magnitude =
                value < 0 ? uint64_t{0} - static_cast<uint64_t>(value)
                          : static_cast<uint64_t>(value);
            return Value::from_smi(std::bit_width(magnitude));
        }
        if(has_native_layout<BigInt>(self))
        {
            return CL_TRY(int_value_from_uint64(
                thread, bigint_abs_bit_length(self.get_ptr<BigInt>()->view())));
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"int.bit_length expects an int receiver");
    }

    [[nodiscard]] static Value native_int_bit_count(ThreadState *thread,
                                                    Value self)
    {
        if(is_smi_or_bool_value(self))
        {
            int64_t value = smi_or_bool_as_int(self);
            uint64_t magnitude =
                value < 0 ? uint64_t{0} - static_cast<uint64_t>(value)
                          : static_cast<uint64_t>(value);
            return Value::from_smi(std::popcount(magnitude));
        }
        if(has_native_layout<BigInt>(self))
        {
            return CL_TRY(int_value_from_uint64(
                thread, bigint_abs_bit_count(self.get_ptr<BigInt>()->view())));
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"int.bit_count expects an int receiver");
    }

    [[nodiscard]] static Expected<int64_t>
    int_to_bytes_length(ThreadState *thread, Value length)
    {
        if(is_smi_or_bool_value(length))
            return Expected<int64_t>::ok(smi_or_bool_as_int(length));
        if(!has_native_layout<BigInt>(length))
            return Expected<int64_t>::raise_exception(
                thread, L"TypeError",
                L"int.to_bytes length must be an integer");

        int64_t count =
            CL_TRY(bigint_to_int64(thread, length.get_ptr<BigInt>()->view()));
        if(count < std::numeric_limits<ptrdiff_t>::min() ||
           count > std::numeric_limits<ptrdiff_t>::max())
            return Expected<int64_t>::raise_exception(
                thread, L"OverflowError",
                L"Python int too large to convert to C ssize_t");
        return Expected<int64_t>::ok(count);
    }

    [[nodiscard]] static Expected<int64_t>
    validate_int_to_bytes_args(ThreadState *thread, Value self, Value length,
                               Value byteorder)
    {
        if(!is_intlike_value(self))
            return Expected<int64_t>::raise_exception(
                thread, L"TypeError", L"int.to_bytes expects an int receiver");
        int64_t count = CL_TRY(int_to_bytes_length(thread, length));
        if(!has_native_layout<String>(byteorder))
            return Expected<int64_t>::raise_exception(
                thread, L"TypeError", L"int.to_bytes byteorder must be str");
        return Expected<int64_t>::ok(count);
    }

    [[nodiscard]] static Value int_to_bytes_preflight(ThreadState *thread,
                                                      Value self, Value length,
                                                      Value byteorder)
    {
        (void)CL_TRY(
            validate_int_to_bytes_args(thread, self, length, byteorder));
        return Value::None();
    }

    enum class IntByteOrder
    {
        Big,
        Little,
    };

    enum class IntByteSignedness
    {
        Unsigned,
        Signed,
    };

    static bool int_fits_in_bytes(ConstBigIntView view, size_t count,
                                  IntByteSignedness signedness)
    {
        if(view.signum == 0)
            return true;
        if(count == 0)
            return false;

        size_t bits = bigint_abs_bit_length(view);
        if(signedness == IntByteSignedness::Unsigned)
            return (bits - 1) / 8 < count;
        if(bits / 8 < count)
            return true;

        // A negative power of two can use the high bit as both magnitude
        // and sign, e.g. -128 in one byte. Inspect low limbs only at that edge.
        return view.signum < 0 && bits / 8 == count && bits % 8 == 0 &&
               std::has_single_bit(view.digits[view.n_digits - 1]) &&
               std::all_of(
                   view.digits, view.digits + view.n_digits - 1,
                   [](digit_t digit) { return digit == 0; });
    }

    static void write_int_bytes(ConstBigIntView view, std::span<uint8_t> output,
                                IntByteOrder order)
    {
        constexpr size_t bytes_per_digit = kDigitBits / 8;
        const bool negative = view.signum < 0;
        unsigned carry = negative ? 1 : 0;
        for(size_t i = 0; i < output.size(); ++i)
        {
            size_t limb = i / bytes_per_digit;
            uint8_t byte =
                limb < view.n_digits
                    ? static_cast<uint8_t>(view.digits[limb] >>
                                           (8 * (i % bytes_per_digit)))
                    : 0;
            if(negative)
            {
                unsigned complemented = (byte ^ 0xffu) + carry;
                byte = static_cast<uint8_t>(complemented);
                carry = complemented >> 8;
            }
            size_t destination =
                order == IntByteOrder::Little ? i : output.size() - 1 - i;
            output[destination] = byte;
        }
    }

    [[nodiscard]] static Value int_to_bytes_impl(ThreadState *thread,
                                                 Value self, Value length,
                                                 Value byteorder,
                                                 Value is_signed)
    {
        // Preflight runs before the truth callback. Read the same immutable
        // payloads again here, with no borrowed native view crossing the call.
        int64_t length_value =
            CL_TRY(validate_int_to_bytes_args(thread, self, length, byteorder));
        assert(is_signed.is_bool());
        const auto *text = byteorder.get_ptr<String>();
        std::wstring_view order_text(text->data, size_t(text->count.extract()));
        IntByteOrder order;
        if(order_text == L"big")
            order = IntByteOrder::Big;
        else if(order_text == L"little")
            order = IntByteOrder::Little;
        else
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"byteorder must be either 'little' or 'big'");
        if(length_value < 0)
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"length argument must be non-negative");

        if(length_value > value_smi_max ||
           static_cast<uint64_t>(length_value) >
               std::numeric_limits<size_t>::max() - sizeof(Bytes) -
                   value_ptr_granularity)
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"byte string is too large");
        size_t count = static_cast<size_t>(length_value);
        IntByteSignedness signedness = is_signed == Value::True()
                                           ? IntByteSignedness::Signed
                                           : IntByteSignedness::Unsigned;
        StackRoot<Value> receiver(thread, self);
        SmiViewStorage smi_storage;
        {
            ConstBigIntView view =
                intlike_value_bigint_view(receiver.value(), &smi_storage);
            if(view.signum < 0 && signedness == IntByteSignedness::Unsigned)
                return thread->set_pending_builtin_exception_string(
                    L"OverflowError",
                    L"can't convert negative int to unsigned");
            if(!int_fits_in_bytes(view, count, signedness))
                return thread->set_pending_builtin_exception_string(
                    L"OverflowError", L"int too big to convert");
        }

        StackRoot<TValue<Bytes>> output(
            thread, thread->make_object_value<Bytes>(
                        TValue<SMI>::from_smi(length_value)));
        // Acquire the payload pointers after allocation and fill synchronously.
        write_int_bytes(
            intlike_value_bigint_view(receiver.value(), &smi_storage),
            {output.extract()->data, count}, order);
        return output.value().raw_value();
    }

    [[nodiscard]] static Value
    int_from_bytes_is_little_endian(ThreadState *thread, Value byteorder)
    {
        auto text = CL_TRY(TValue<String>::from_value_or_raise(
            thread, byteorder, L"TypeError",
            L"int.from_bytes byteorder must be str"));
        std::wstring_view order = string_view(text);
        if(order == L"big")
            return Value::False();
        if(order == L"little")
            return Value::True();
        return thread->set_pending_builtin_exception_string(
            L"ValueError", L"byteorder must be either 'little' or 'big'");
    }

    static Value int_from_bytes_has_bytes_hook(ThreadState *thread,
                                               Value source)
    {
        if(thread->class_of_value(source) ==
           thread->get_machine()->bytes_class())
            return Value::False();
        bool has_hook =
            resolve_special_method_read_descriptor(
                thread, source, thread->dunder_name(DunderName::Bytes))
                .is_found();
        return has_hook ? Value::True() : Value::False();
    }

    [[nodiscard]] static Value read_int_bytes(ThreadState *thread,
                                              std::span<const uint8_t> input,
                                              IntByteOrder order,
                                              IntByteSignedness signedness)
    {
        if(input.empty())
            return Value::from_smi(0);

        auto byte_at = [&input, order](size_t from_low) {
            return input[order == IntByteOrder::Little
                             ? from_low
                             : input.size() - 1 - from_low];
        };
        size_t count = input.size();
        const bool negative = signedness == IntByteSignedness::Signed &&
                              (byte_at(count - 1) & 0x80u) != 0;
        if(negative)
        {
            while(count > 1 && byte_at(count - 1) == 0xff &&
                  (byte_at(count - 2) & 0x80u) != 0)
                --count;
        }
        else
        {
            while(count > 0 && byte_at(count - 1) == 0)
                --count;
        }

        constexpr size_t bytes_per_digit = kDigitBits / 8;
        BigIntScratch scratch((count + bytes_per_digit - 1) / bytes_per_digit);
        MutableBigIntView magnitude = scratch.mutable_view();
        magnitude.n_digits = magnitude.capacity;
        magnitude.signum = negative ? -1 : 1;
        std::fill_n(magnitude.digits, magnitude.n_digits, digit_t{0});
        unsigned carry = negative ? 1 : 0;
        for(size_t i = 0; i < count; ++i)
        {
            unsigned byte = byte_at(i);
            if(negative)
            {
                byte = (byte ^ 0xffu) + carry;
                carry = byte >> 8;
                byte &= 0xffu;
            }
            magnitude.digits[i / bytes_per_digit] |=
                static_cast<digit_t>(byte) << (8 * (i % bytes_per_digit));
        }
        // Drop the borrowed payload view before allocating the result.
        input = {};
        return CL_TRY(
            finalize_bigint(thread, normalize_bigint_view(magnitude)));
    }

    [[nodiscard]] static Value int_from_bytes_impl(ThreadState *thread,
                                                   Value source,
                                                   Value little_endian,
                                                   Value is_signed)
    {
        assert(little_endian.is_bool() && is_signed.is_bool());
        IntByteOrder order = little_endian == Value::True()
                                 ? IntByteOrder::Little
                                 : IntByteOrder::Big;
        IntByteSignedness signedness = is_signed == Value::True()
                                           ? IntByteSignedness::Signed
                                           : IntByteSignedness::Unsigned;
        if(has_native_layout<Bytes>(source))
            return read_int_bytes(
                thread, bytes_view(TValue<Bytes>::from_value_assumed(source)),
                order, signedness);
        auto array = CL_TRY(TValue<ByteArray>::from_value_or_raise(
            thread, source, L"TypeError",
            L"int.from_bytes expects bytes or bytearray storage"));
        return read_int_bytes(thread, array.extract()->view(), order,
                              signedness);
    }

    static Value intlike_hash_value(ThreadState *thread, Value self)
    {
        Expected<TValue<SMI>> hash = canonicalize_hash_result(thread, self);
        return hash.value().raw_value();
    }

    static Value native_int_hash(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__hash__ expects an int receiver");
        }
        return intlike_hash_value(thread, self);
    }

    static Value intlike_bool_value(Value self)
    {
        bool truth = is_smi_or_bool_value(self)
                         ? smi_or_bool_as_int(self) != 0
                         : self.get_ptr<BigInt>()->signum() != 0;
        return truth ? Value::True() : Value::False();
    }

    static Value native_int_bool(ThreadState *thread, Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"int.__bool__ expects an int receiver");
        }
        return intlike_bool_value(self);
    }

    static bool try_get_smi_or_bool(Value value, int64_t *out)
    {
        if(unlikely(is_smi_or_bool_value(value)))
        {
            *out = smi_or_bool_as_int(value);
            return true;
        }
        return false;
    }

    static Value int_overflow_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"OverflowError", L"integer overflow");
    }

    static Value int_zero_division_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"ZeroDivisionError", L"division by zero");
    }

    static Value int_negative_shift_count_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"ValueError", L"negative shift count");
    }

    static Value int_result_or_overflow(ThreadState *thread, int64_t result)
    {
        if(unlikely(result < value_smi_min || result > value_smi_max))
        {
            return int_overflow_error(thread);
        }
        return Value::from_smi(result);
    }

    struct SMIAddOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__add__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            int64_t result;
            if(unlikely(__builtin_add_overflow(left, right, &result)))
            {
                return int_overflow_error(thread);
            }
            return int_result_or_overflow(thread, result);
        }
    };

    struct SMIRAddOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__radd__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIAddOperator{}(thread, left, right);
        }
    };

    struct SMISubOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__sub__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            int64_t result;
            if(unlikely(__builtin_sub_overflow(left, right, &result)))
            {
                return int_overflow_error(thread);
            }
            return int_result_or_overflow(thread, result);
        }
    };

    struct SMIRSubOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rsub__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMISubOperator{}(thread, right, left);
        }
    };

    struct SMIMulOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__mul__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            int64_t result;
            if(unlikely(__builtin_mul_overflow(left, right, &result)))
            {
                return int_overflow_error(thread);
            }
            return int_result_or_overflow(thread, result);
        }
    };

    struct SMIRMulOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rmul__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIMulOperator{}(thread, left, right);
        }
    };

    struct IntAddOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__add__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_add(thread, left, right).raw_value();
        }
    };

    struct IntRAddOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__radd__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntAddOperator{}(thread, left, right);
        }
    };

    struct IntSubOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__sub__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_sub(thread, left, right).raw_value();
        }
    };

    struct IntRSubOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rsub__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntSubOperator{}(thread, right, left);
        }
    };

    struct IntMulOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__mul__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_mul(thread, left, right).raw_value();
        }
    };

    struct IntRMulOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rmul__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntMulOperator{}(thread, left, right);
        }
    };

    struct IntTrueDivOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::TrueDiv;
        static constexpr const wchar_t *receiver_error =
            L"int.__truediv__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            double result = CL_TRY(bigint_true_divide(thread, left, right));
            return thread->make_object_value<Float>(result).raw_value();
        }
    };

    struct IntRTrueDivOperator
    {
        static constexpr auto effects = IntTrueDivOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::RTrueDiv;
        static constexpr const wchar_t *receiver_error =
            L"int.__rtruediv__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntTrueDivOperator{}(thread, right, left);
        }
    };

    struct SMITrueDivOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::TrueDiv;
        static constexpr const wchar_t *receiver_error =
            L"int.__truediv__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(unlikely(right == 0))
            {
                return int_zero_division_error(thread);
            }
            constexpr int64_t exact_double_limit = int64_t{1} << 53;
            if(left >= -exact_double_limit && left <= exact_double_limit &&
               right >= -exact_double_limit && right <= exact_double_limit)
            {
                return thread
                    ->make_object_value<Float>(double(left) / double(right))
                    .raw_value();
            }
            SmiViewStorage left_storage;
            SmiViewStorage right_storage;
            return IntTrueDivOperator{}(thread,
                                        smi_bigint_view(left, &left_storage),
                                        smi_bigint_view(right, &right_storage));
        }
    };

    struct SMIRTrueDivOperator
    {
        static constexpr auto effects = SMITrueDivOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::RTrueDiv;
        static constexpr const wchar_t *receiver_error =
            L"int.__rtruediv__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMITrueDivOperator{}(thread, right, left);
        }
    };

    static Value int_zero_to_negative_power_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"ZeroDivisionError", L"zero to a negative power");
    }

    static Value int_float_pow_result(ThreadState *thread, double base,
                                      double exponent, bool negative_result)
    {
        double magnitude = std::pow(std::abs(base), exponent);
        if(std::isinf(magnitude))
        {
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"float power result too large");
        }
        double result = negative_result ? -magnitude : magnitude;
        return thread->make_object_value<Float>(result).raw_value();
    }

    static Value int_bigint_negative_exponent_pow(ThreadState *thread,
                                                  ConstBigIntView base,
                                                  ConstBigIntView exponent)
    {
        assert(exponent.signum < 0);
        Expected<double> exponent_double = bigint_to_double(thread, exponent);
        if(exponent_double.has_exception())
        {
            return Value::exception_marker();
        }
        Expected<double> base_double = bigint_to_double(thread, base);
        if(base_double.has_exception())
        {
            return Value::exception_marker();
        }
        if(base.signum == 0)
        {
            return int_zero_to_negative_power_error(thread);
        }
        bool negative_result = base.signum < 0 && bigint_is_odd(exponent);
        return int_float_pow_result(thread, base_double.value(),
                                    exponent_double.value(), negative_result);
    }

    static Value int_smi_pow_nonnegative(ThreadState *thread, int64_t base,
                                         int64_t exponent)
    {
        assert(exponent >= 0);
        int64_t result = 1;
        int64_t power = base;
        uint64_t remaining = static_cast<uint64_t>(exponent);

        auto fallback_to_bigint = [&]() {
            SmiViewStorage base_storage;
            SmiViewStorage exponent_storage;
            return bigint_pow_nonnegative(
                       thread, smi_bigint_view(base, &base_storage),
                       smi_bigint_view(exponent, &exponent_storage))
                .raw_value();
        };

        while(remaining != 0)
        {
            if((remaining & 1) != 0)
            {
                int64_t product;
                if(unlikely(__builtin_mul_overflow(result, power, &product)))
                {
                    return fallback_to_bigint();
                }
                if(unlikely(product < value_smi_min || product > value_smi_max))
                {
                    return fallback_to_bigint();
                }
                result = product;
            }
            remaining >>= 1;
            if(remaining != 0)
            {
                int64_t square;
                if(unlikely(__builtin_mul_overflow(power, power, &square)))
                {
                    return fallback_to_bigint();
                }
                if(unlikely(square < value_smi_min || square > value_smi_max))
                {
                    return fallback_to_bigint();
                }
                power = square;
            }
        }

        return Value::from_smi(result);
    }

    struct SMIPowOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__pow__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(right == 0)
            {
                return Value::from_smi(1);
            }
            if(right < 0)
            {
                if(left == 0)
                {
                    return int_zero_to_negative_power_error(thread);
                }
                bool negative_result = left < 0 && (right & 1) != 0;
                return int_float_pow_result(thread, static_cast<double>(left),
                                            static_cast<double>(right),
                                            negative_result);
            }
            return int_smi_pow_nonnegative(thread, left, right);
        }
    };

    struct SMIRPowOperator
    {
        static constexpr auto effects = SMIPowOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rpow__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIPowOperator{}(thread, right, left);
        }
    };

    struct IntPowOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__pow__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            if(right.signum == 0)
            {
                return Value::from_smi(1);
            }
            if(right.signum < 0)
            {
                return int_bigint_negative_exponent_pow(thread, left, right);
            }
            return bigint_pow_nonnegative(thread, left, right).raw_value();
        }
    };

    struct IntRPowOperator
    {
        static constexpr auto effects = IntPowOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rpow__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntPowOperator{}(thread, right, left);
        }
    };

    static int64_t floor_div_smi_values(int64_t left, int64_t right)
    {
        int64_t quotient = left / right;
        int64_t remainder = left % right;
        if(remainder != 0 && ((remainder < 0) != (right < 0)))
        {
            quotient -= 1;
        }
        return quotient;
    }

    static int64_t modulo_smi_values(int64_t left, int64_t right)
    {
        int64_t remainder = left % right;
        if(remainder != 0 && ((remainder < 0) != (right < 0)))
        {
            remainder += right;
        }
        return remainder;
    }

    enum class ShiftCountStatus
    {
        Converted,
        TooLarge
    };

    static Expected<ShiftCountStatus>
    bigint_view_to_shift_count(ThreadState *thread, ConstBigIntView view,
                               uint64_t *out)
    {
        assert(is_normalized_bigint_view(view));
        if(view.signum < 0)
        {
            return Expected<ShiftCountStatus>::raise_exception(
                thread, L"ValueError", L"negative shift count");
        }
        if(view.n_digits > 2)
        {
            return Expected<ShiftCountStatus>::ok(ShiftCountStatus::TooLarge);
        }

        uint64_t shift = view.n_digits > 0 ? view.digits[0] : 0;
        if(view.n_digits > 1)
        {
            shift |= uint64_t(view.digits[1]) << kDigitBits;
        }
        *out = shift;
        return Expected<ShiftCountStatus>::ok(ShiftCountStatus::Converted);
    }

    struct SMIFloorDivOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__floordiv__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(unlikely(right == 0))
            {
                return int_zero_division_error(thread);
            }
            if(unlikely(left == value_smi_min && right == -1))
            {
                return int_overflow_error(thread);
            }
            return Value::from_smi(floor_div_smi_values(left, right));
        }
    };

    struct SMIRFloorDivOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rfloordiv__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIFloorDivOperator{}(thread, right, left);
        }
    };

    struct IntFloorDivOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__floordiv__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_floor_div(thread, left, right).raw_value();
        }
    };

    struct IntRFloorDivOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rfloordiv__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntFloorDivOperator{}(thread, right, left);
        }
    };

    struct SMIModOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__mod__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(unlikely(right == 0))
            {
                return int_zero_division_error(thread);
            }
            return Value::from_smi(modulo_smi_values(left, right));
        }
    };

    struct IntModOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__mod__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_mod(thread, left, right).raw_value();
        }
    };

    struct IntRModOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rmod__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntModOperator{}(thread, right, left);
        }
    };

    struct SMIRModOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rmod__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIModOperator{}(thread, right, left);
        }
    };

    struct SMILShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__lshift__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(unlikely(right < 0))
            {
                return int_negative_shift_count_error(thread);
            }
            int64_t headroom_bits = count_left_shift_headroom_bits(left);
            if(unlikely(uint64_t(right) >= uint64_t(int64_storage_bits) ||
                        (left != 0 &&
                         right + int64_t(value_tag_bits) > headroom_bits)))
            {
                return int_overflow_error(thread);
            }
            Value left_value = Value::from_smi(left);
            Value result;
            result.as.integer =
                static_cast<int64_t>(uint64_t(left_value.as.integer) << right);
            return result;
        }
    };

    struct SMIRLShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rlshift__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMILShiftOperator{}(thread, right, left);
        }
    };

    struct IntLShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__lshift__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            uint64_t shift_amount = 0;
            Expected<ShiftCountStatus> status =
                bigint_view_to_shift_count(thread, right, &shift_amount);
            if(status.has_exception())
            {
                return Value::exception_marker();
            }
            if(status.value() == ShiftCountStatus::TooLarge)
            {
                return int_overflow_error(thread);
            }
            return bigint_lshift(thread, left, shift_amount).raw_value();
        }
    };

    struct IntRLShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rlshift__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntLShiftOperator{}(thread, right, left);
        }
    };

    struct SMIRShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rshift__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            if(unlikely(right < 0))
            {
                return int_negative_shift_count_error(thread);
            }
            if(unlikely(right >= int64_storage_bits))
            {
                return Value::from_smi(left >> int64_value_bits);
            }
            return Value::from_smi(left >> right);
        }
    };

    struct IntRShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rshift__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            uint64_t shift_amount = 0;
            Expected<ShiftCountStatus> status =
                bigint_view_to_shift_count(thread, right, &shift_amount);
            if(status.has_exception())
            {
                return Value::exception_marker();
            }
            if(status.value() == ShiftCountStatus::TooLarge)
            {
                return Value::from_smi(left.signum < 0 ? -1 : 0);
            }
            return bigint_rshift(thread, left, shift_amount).raw_value();
        }
    };

    struct IntRRShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rrshift__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntRShiftOperator{}(thread, right, left);
        }
    };

    struct SMIRRShiftOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__rrshift__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIRShiftOperator{}(thread, right, left);
        }
    };

    struct SMIAndOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__and__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            (void)thread;
            return Value::from_smi(left & right);
        }
    };

    struct SMIRAndOperator
    {
        static constexpr auto effects = SMIAndOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rand__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIAndOperator{}(thread, right, left);
        }
    };

    struct SMIXorOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__xor__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            (void)thread;
            return Value::from_smi(left ^ right);
        }
    };

    struct SMIRXorOperator
    {
        static constexpr auto effects = SMIXorOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rxor__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIXorOperator{}(thread, right, left);
        }
    };

    struct SMIOrOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__or__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            (void)thread;
            return Value::from_smi(left | right);
        }
    };

    struct SMIROrOperator
    {
        static constexpr auto effects = SMIOrOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__ror__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t left, int64_t right) const
        {
            return SMIOrOperator{}(thread, right, left);
        }
    };

    struct IntAndOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__and__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_and(thread, left, right).raw_value();
        }
    };

    struct IntRAndOperator
    {
        static constexpr auto effects = IntAndOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rand__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntAndOperator{}(thread, right, left);
        }
    };

    struct IntXorOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__xor__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_xor(thread, left, right).raw_value();
        }
    };

    struct IntRXorOperator
    {
        static constexpr auto effects = IntXorOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__rxor__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntXorOperator{}(thread, right, left);
        }
    };

    struct IntOrOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__or__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return bigint_or(thread, left, right).raw_value();
        }
    };

    struct IntROrOperator
    {
        static constexpr auto effects = IntOrOperator::effects;
        static constexpr auto semantics = TrustedHandlerSemantics::Generic;
        static constexpr const wchar_t *receiver_error =
            L"int.__ror__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            return IntOrOperator{}(thread, right, left);
        }
    };

    struct SMINegOperator
    {
        static constexpr auto effects =
            TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;
        static constexpr const wchar_t *receiver_error =
            L"int.__neg__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t value) const
        {
            if(unlikely(value == value_smi_min))
            {
                SmiViewStorage smi_storage;
                Expected<Value> result =
                    bigint_negate(thread, smi_bigint_view(value, &smi_storage));
                if(result.has_exception())
                {
                    return Value::exception_marker();
                }
                return result.value();
            }
            return Value::from_smi(-value);
        }
    };

    struct SMIAbsOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__abs__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t value) const
        {
            return value < 0 ? SMINegOperator{}(thread, value)
                             : Value::from_smi(value);
        }
    };

    static Value trusted_bigint_abs(ThreadState *thread, Value self)
    {
        BigInt *bigint = self.get_ptr<BigInt>();
        if(bigint->view().signum < 0)
        {
            return CL_TRY(bigint_negate(thread, bigint->view()));
        }
        return self;
    }

    static Value native_int_abs(ThreadState *thread, Value self)
    {
        int64_t value;
        if(try_get_smi_or_bool(self, &value))
        {
            return SMIAbsOperator{}(thread, value);
        }
        if(has_native_layout<BigInt>(self))
        {
            BigInt *integer = self.get_ptr<BigInt>();
            if(integer->signum() < 0 || integer->get_shape()->get_class() ==
                                            thread->get_machine()->int_class())
            {
                return trusted_bigint_abs(thread, self);
            }
            return CL_TRY(finalize_bigint(thread, integer->view()));
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", SMIAbsOperator::receiver_error);
    }

    struct SMIPosOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"int.__pos__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t value) const
        {
            (void)thread;
            return Value::from_smi(value);
        }
    };

    struct SMIInvertOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__invert__ expects an int receiver";

        Value operator()(ThreadState *thread, int64_t value) const
        {
            (void)thread;
            return Value::from_smi(~value);
        }
    };

    struct IntInvertOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__invert__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView value) const
        {
            return bigint_invert(thread, value).raw_value();
        }
    };

    struct IntEqOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__eq__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) == 0 ? Value::True()
                                                    : Value::False();
        }
    };

    struct IntNeOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__ne__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) != 0 ? Value::True()
                                                    : Value::False();
        }
    };

    struct IntLtOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__lt__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) < 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct IntLeOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__le__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) <= 0 ? Value::True()
                                                    : Value::False();
        }
    };

    struct IntGtOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__gt__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) > 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct IntGeOperator
    {
        static constexpr const wchar_t *receiver_error =
            L"int.__ge__ expects an int receiver";

        Value operator()(ThreadState *thread, ConstBigIntView left,
                         ConstBigIntView right) const
        {
            (void)thread;
            return compare_bigint(left, right) >= 0 ? Value::True()
                                                    : Value::False();
        }
    };

    static Value native_int_neg(ThreadState *thread, Value self)
    {
        int64_t value;
        if(try_get_smi_or_bool(self, &value))
        {
            return SMINegOperator{}(thread, value);
        }
        if(has_native_layout<BigInt>(self))
        {
            BigInt *bigint = native_cast<BigInt>(self);
            Expected<Value> result = bigint_negate(thread, bigint->view());
            if(result.has_exception())
            {
                return Value::exception_marker();
            }
            return result.value();
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", SMINegOperator::receiver_error);
    }

    static Value native_int_pos(ThreadState *thread, Value self)
    {
        if(self.is_smi())
        {
            return self;
        }
        if(has_native_layout<BigInt>(self))
        {
            BigInt *integer = self.get_ptr<BigInt>();
            if(integer->get_shape()->get_class() ==
               thread->get_machine()->int_class())
            {
                return self;
            }
            return CL_TRY(finalize_bigint(thread, integer->view()));
        }
        if(self == Value::True())
        {
            return Value::from_smi(1);
        }
        if(self == Value::False())
        {
            return Value::from_smi(0);
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", SMIPosOperator::receiver_error);
    }

    template <typename Operator>
    static Value native_int_bigint_binary_operator(ThreadState *thread,
                                                   Value self, Value other)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operator::receiver_error);
        }
        if(!is_intlike_value(other))
        {
            return Value::NotImplemented();
        }

        SmiViewStorage self_storage;
        SmiViewStorage other_storage;
        ConstBigIntView self_view =
            intlike_value_bigint_view(self, &self_storage);
        ConstBigIntView other_view =
            intlike_value_bigint_view(other, &other_storage);
        return Operator{}(thread, self_view, other_view);
    }

    template <typename SMIOperator, typename BigIntOperator>
    static Value native_int_true_divide(ThreadState *thread, Value self,
                                        Value other)
    {
        int64_t left;
        int64_t right;
        if(try_get_smi_or_bool(self, &left) &&
           try_get_smi_or_bool(other, &right))
        {
            return SMIOperator{}(thread, left, right);
        }
        return native_int_bigint_binary_operator<BigIntOperator>(thread, self,
                                                                 other);
    }

    static Value native_int_binary_pow(ThreadState *thread, Value self,
                                       Value other)
    {
        return native_int_bigint_binary_operator<IntPowOperator>(thread, self,
                                                                 other);
    }

    static Value native_int_binary_rpow(ThreadState *thread, Value self,
                                        Value other)
    {
        return native_int_bigint_binary_operator<IntRPowOperator>(thread, self,
                                                                  other);
    }

    static Value native_int_ternary_pow(ThreadState *thread, Value self,
                                        Value other, Value modulo)
    {
        if(modulo == Value::None())
        {
            return native_int_binary_pow(thread, self, other);
        }
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", IntPowOperator::receiver_error);
        }
        if(!is_intlike_value(other) || !is_intlike_value(modulo))
        {
            return Value::NotImplemented();
        }

        SmiViewStorage self_storage;
        SmiViewStorage other_storage;
        SmiViewStorage modulo_storage;
        Expected<Value> result = bigint_modular_pow(
            thread, intlike_value_bigint_view(self, &self_storage),
            intlike_value_bigint_view(other, &other_storage),
            intlike_value_bigint_view(modulo, &modulo_storage));
        if(result.has_exception())
        {
            return Value::exception_marker();
        }
        return result.value();
    }

    static Value native_int_ternary_rpow(ThreadState *thread, Value self,
                                         Value other, Value modulo)
    {
        if(modulo == Value::None())
        {
            return native_int_binary_rpow(thread, self, other);
        }
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", IntRPowOperator::receiver_error);
        }
        if(!is_intlike_value(other) || !is_intlike_value(modulo))
        {
            return Value::NotImplemented();
        }

        SmiViewStorage self_storage;
        SmiViewStorage other_storage;
        SmiViewStorage modulo_storage;
        Expected<Value> result = bigint_modular_pow(
            thread, intlike_value_bigint_view(other, &other_storage),
            intlike_value_bigint_view(self, &self_storage),
            intlike_value_bigint_view(modulo, &modulo_storage));
        if(result.has_exception())
        {
            return Value::exception_marker();
        }
        return result.value();
    }

    template <typename Operator>
    static Value native_int_bigint_unary_operator(ThreadState *thread,
                                                  Value self)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operator::receiver_error);
        }

        SmiViewStorage storage;
        ConstBigIntView view = intlike_value_bigint_view(self, &storage);
        return Operator{}(thread, view);
    }

    template <typename Operator>
    static Value native_int_compare_operator(ThreadState *thread, Value self,
                                             Value other)
    {
        if(!is_intlike_value(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operator::receiver_error);
        }
        if(!is_intlike_value(other))
        {
            return Value::NotImplemented();
        }

        SmiViewStorage left_storage;
        SmiViewStorage right_storage;
        ConstBigIntView left = intlike_value_bigint_view(self, &left_storage);
        ConstBigIntView right =
            intlike_value_bigint_view(other, &right_storage);
        return Operator{}(thread, left, right);
    }

    template <typename Operator>
    static Value trusted_intlike_intlike_operator(ThreadState *thread,
                                                  Value left_value,
                                                  Value right_value)
    {
        return Operator{}(thread, smi_or_bool_as_int(left_value),
                          smi_or_bool_as_int(right_value));
    }

    template <typename Operator>
    static Value trusted_intlike_bigint_operator(ThreadState *thread,
                                                 Value left_value,
                                                 Value right_value)
    {
        SmiViewStorage left_storage;
        SmiViewStorage right_storage;
        ConstBigIntView left =
            intlike_value_bigint_view(left_value, &left_storage);
        ConstBigIntView right =
            intlike_value_bigint_view(right_value, &right_storage);
        return Operator{}(thread, left, right);
    }

    template <typename Operator>
    static Value trusted_intlike_bigint_unary_operator(ThreadState *thread,
                                                       Value value)
    {
        SmiViewStorage storage;
        ConstBigIntView view = intlike_value_bigint_view(value, &storage);
        return Operator{}(thread, view);
    }

    template <typename Operator>
    static Value trusted_intlike_unary_operator(ThreadState *thread,
                                                Value value)
    {
        return Operator{}(thread, smi_or_bool_as_int(value));
    }

    static Value trusted_smi_or_bool_truth(ThreadState *thread, Value self)
    {
        (void)thread;
        return smi_or_bool_as_int(self) != 0 ? Value::True() : Value::False();
    }

    static Value trusted_bigint_truth(ThreadState *thread, Value self)
    {
        (void)thread;
        return self.get_ptr<BigInt>()->signum() != 0 ? Value::True()
                                                     : Value::False();
    }

    using IntInlineBoolHandler =
        TrustedHandlerDefinition<trusted_smi_or_bool_truth,
                                 TrustedHandlerEffects::None>;
    using IntBigIntBoolHandler =
        TrustedHandlerDefinition<trusted_bigint_truth,
                                 TrustedHandlerEffects::None>;

    static Value trusted_smi_or_bool_hash(ThreadState *thread, Value value)
    {
        (void)thread;
        int64_t hash = smi_or_bool_as_int(value);
        return Value::from_smi(hash == -1 ? -2 : hash);
    }

    static Value trusted_bigint_hash(ThreadState *thread, Value value)
    {
        (void)thread;
        return intlike_hash_value(thread, value);
    }

    static bool is_smi_or_bool_shape_key(ShapeKey key)
    {
        return key == ShapeKey::from_value(Value::from_smi(0)) ||
               key == ShapeKey::from_value(Value::False());
    }

    static bool is_intlike_shape_key(VirtualMachine *vm, ShapeKey key)
    {
        return is_smi_or_bool_shape_key(key) ||
               key == ShapeKey::from_shape(
                          vm->int_class()->get_instance_root_shape());
    }

    static bool is_float_shape_key(VirtualMachine *vm, ShapeKey key)
    {
        return key == ShapeKey::from_shape(
                          vm->float_class()->get_instance_root_shape());
    }

    static bool is_bigint_shape_key(VirtualMachine *vm, ShapeKey key)
    {
        return key ==
               ShapeKey::from_shape(vm->int_class()->get_instance_root_shape());
    }

    using SMIAbsHandler =
        TrustedHandlerDefinition<trusted_intlike_unary_operator<SMIAbsOperator>,
                                 TrustedHandlerEffects::Allocate |
                                     TrustedHandlerEffects::MayRaise,
                                 TrustedHandlerSemantics::Generic>;
    using BigIntAbsHandler =
        TrustedHandlerDefinition<trusted_bigint_abs,
                                 TrustedHandlerEffects::Allocate |
                                     TrustedHandlerEffects::MayRaise,
                                 TrustedHandlerSemantics::Generic>;

    static TrustedResolution resolve_trusted_int_abs_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)operand1_key;
        (void)order;
        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(is_smi_or_bool_shape_key(operand0_key))
        {
            return SMIAbsHandler::resolution();
        }
        if(is_bigint_shape_key(vm, operand0_key))
        {
            return BigIntAbsHandler::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    class IntBoolResolver final
        : public TrustedHandlerResolverBase<IntInlineBoolHandler,
                                            IntBigIntBoolHandler>
    {
    public:
        static TrustedResolution resolve(VirtualMachine *vm,
                                         ShapeKey operand0_key,
                                         ShapeKey operand1_key,
                                         TrustedHandlerOperandOrder order,
                                         TrustedHandlerArity requested_arity)
        {
            (void)operand1_key;
            (void)order;
            if(requested_arity != TrustedHandlerArity::Unary)
            {
                return TrustedResolution::no_trusted_handler_call_untrusted();
            }
            if(is_smi_or_bool_shape_key(operand0_key))
            {
                return IntInlineBoolHandler::resolution();
            }
            if(is_bigint_shape_key(vm, operand0_key))
            {
                return IntBigIntBoolHandler::resolution();
            }
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
    };

    static TrustedResolution resolve_trusted_int_hash_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)operand1_key;
        (void)order;

        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(is_smi_or_bool_shape_key(operand0_key))
        {
            return TrustedHandlerDefinition<
                trusted_smi_or_bool_hash,
                TrustedHandlerEffects::None>::resolution();
        }
        if(is_bigint_shape_key(vm, operand0_key))
        {
            return TrustedHandlerDefinition<
                trusted_bigint_hash, TrustedHandlerEffects::None>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename Operator>
    static TrustedResolution resolve_trusted_int_bigint_binary_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key)
    {
        if(is_intlike_shape_key(vm, operand0_key) &&
           is_intlike_shape_key(vm, operand1_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_bigint_operator<Operator>,
                TrustedHandlerEffects::Allocate |
                    TrustedHandlerEffects::MayRaise>::resolution();
        }
        if((is_intlike_shape_key(vm, operand0_key) &&
            is_float_shape_key(vm, operand1_key)) ||
           (is_float_shape_key(vm, operand0_key) &&
            is_intlike_shape_key(vm, operand1_key)))
        {
            return TrustedResolution::known_not_implemented_skip_method();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename NormalOperator, typename ReflectedOperator>
    static TrustedResolution resolve_trusted_int_bigint_binary_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(order == TrustedHandlerOperandOrder::Reflected)
        {
            return resolve_trusted_int_bigint_binary_handler<ReflectedOperator>(
                vm, operand0_key, operand1_key);
        }
        return resolve_trusted_int_bigint_binary_handler<NormalOperator>(
            vm, operand0_key, operand1_key);
    }

    template <typename SMIOperator, typename BigIntOperator>
    static TrustedResolution resolve_trusted_int_smi_or_bigint_binary_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key)
    {
        if(is_smi_or_bool_shape_key(operand0_key) &&
           is_smi_or_bool_shape_key(operand1_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_intlike_operator<SMIOperator>,
                SMIOperator::effects, SMIOperator::semantics>::resolution();
        }
        if(is_intlike_shape_key(vm, operand0_key) &&
           is_intlike_shape_key(vm, operand1_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_bigint_operator<BigIntOperator>,
                BigIntOperator::effects,
                BigIntOperator::semantics>::resolution();
        }
        if((is_intlike_shape_key(vm, operand0_key) &&
            is_float_shape_key(vm, operand1_key)) ||
           (is_float_shape_key(vm, operand0_key) &&
            is_intlike_shape_key(vm, operand1_key)))
        {
            return TrustedResolution::known_not_implemented_skip_method();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename NormalSMIOperator, typename ReflectedSMIOperator,
              typename NormalBigIntOperator, typename ReflectedBigIntOperator>
    static TrustedResolution resolve_trusted_int_smi_or_bigint_binary_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(order == TrustedHandlerOperandOrder::Reflected)
        {
            return resolve_trusted_int_smi_or_bigint_binary_handler<
                ReflectedSMIOperator, ReflectedBigIntOperator>(vm, operand0_key,
                                                               operand1_key);
        }
        return resolve_trusted_int_smi_or_bigint_binary_handler<
            NormalSMIOperator, NormalBigIntOperator>(vm, operand0_key,
                                                     operand1_key);
    }

    template <bool Reflected>
    class IntTrueDivResolver final
        : public TrustedHandlerResolverBase<
              TrustedHandlerDefinition<
                  trusted_intlike_intlike_operator<SMITrueDivOperator>,
                  TrustedHandlerEffects::Allocate |
                      TrustedHandlerEffects::MayRaise,
                  TrustedHandlerSemantics::TrueDiv>,
              TrustedHandlerDefinition<
                  trusted_intlike_intlike_operator<SMIRTrueDivOperator>,
                  TrustedHandlerEffects::Allocate |
                      TrustedHandlerEffects::MayRaise,
                  TrustedHandlerSemantics::RTrueDiv>,
              TrustedHandlerDefinition<
                  trusted_intlike_bigint_operator<IntTrueDivOperator>,
                  TrustedHandlerEffects::Allocate |
                      TrustedHandlerEffects::MayRaise,
                  TrustedHandlerSemantics::TrueDiv>,
              TrustedHandlerDefinition<
                  trusted_intlike_bigint_operator<IntRTrueDivOperator>,
                  TrustedHandlerEffects::Allocate |
                      TrustedHandlerEffects::MayRaise,
                  TrustedHandlerSemantics::RTrueDiv>>
    {
    public:
        static TrustedResolution resolve(VirtualMachine *vm,
                                         ShapeKey operand0_key,
                                         ShapeKey operand1_key,
                                         TrustedHandlerOperandOrder order,
                                         TrustedHandlerArity requested_arity)
        {
            if constexpr(Reflected)
            {
                return resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIRTrueDivOperator, SMITrueDivOperator,
                    IntRTrueDivOperator, IntTrueDivOperator>(
                    vm, operand0_key, operand1_key, order, requested_arity);
            }
            return resolve_trusted_int_smi_or_bigint_binary_resolver<
                SMITrueDivOperator, SMIRTrueDivOperator, IntTrueDivOperator,
                IntRTrueDivOperator>(vm, operand0_key, operand1_key, order,
                                     requested_arity);
        }
    };

    static TrustedResolution resolve_trusted_int_pow_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity == TrustedHandlerArity::Binary)
        {
            return resolve_trusted_int_smi_or_bigint_binary_resolver<
                SMIPowOperator, SMIRPowOperator, IntPowOperator,
                IntRPowOperator>(vm, operand0_key, operand1_key, order,
                                 requested_arity);
        }
        if(requested_arity == TrustedHandlerArity::Ternary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static TrustedResolution resolve_trusted_int_rpow_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity == TrustedHandlerArity::Binary)
        {
            return resolve_trusted_int_smi_or_bigint_binary_resolver<
                SMIRPowOperator, SMIPowOperator, IntRPowOperator,
                IntPowOperator>(vm, operand0_key, operand1_key, order,
                                requested_arity);
        }
        if(requested_arity == TrustedHandlerArity::Ternary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename SMIOperator, typename BigIntOperator>
    static TrustedResolution resolve_trusted_int_smi_or_bigint_unary_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)operand1_key;
        (void)order;

        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(is_smi_or_bool_shape_key(operand0_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_unary_operator<SMIOperator>,
                TrustedHandlerEffects::None>::resolution();
        }
        if(is_intlike_shape_key(vm, operand0_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_bigint_unary_operator<BigIntOperator>,
                TrustedHandlerEffects::Allocate |
                    TrustedHandlerEffects::MayRaise>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename Operator>
    static TrustedResolution resolve_trusted_int_unary_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)vm;
        (void)operand1_key;
        (void)order;

        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(is_smi_or_bool_shape_key(operand0_key))
        {
            return TrustedHandlerDefinition<
                trusted_intlike_unary_operator<Operator>,
                Operator::effects>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    BuiltinClassDefinition make_int_class(VirtualMachine *vm)
    {
        ClassObject *cls = ClassObject::make_builtin_class(
            vm, vm->get_or_create_interned_string_value(L"int"), 0, nullptr, 0,
            vm->object_class(), NativeLayoutId::BigInt, SubclassPolicy::Allowed,
            immutable_shape_flags());
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::BigInt};
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    void install_int_class_methods(VirtualMachine *vm)
    {
        ThreadState *thread = vm->get_default_thread();
        SMIAbsHandler::register_with(*vm);
        BigIntAbsHandler::register_with(*vm);
        StackRoot<TValue<Tuple>> int_new_defaults(
            thread, thread->make_object_value<Tuple>(1));
        int_new_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::from_smi(0));
        StackRoot<TValue<Tuple>> int_pow_defaults(
            thread, thread->make_object_value<Tuple>(1));
        int_pow_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                              Value::None());
        BuiltinIntrinsicMethod methods[] = {
            with_defaults(builtin_intrinsic_method(L"__new__", native_int_new,
                                                   L"Create an int object."),
                          int_new_defaults.value()),
            builtin_intrinsic_method(L"__str__", native_int_str,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_int_str,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__int__", native_int_int,
                                     L"Return self as an exact int."),
            builtin_intrinsic_method(L"__index__", native_int_index,
                                     L"Return self as an exact int."),
            builtin_intrinsic_method(L"__trunc__", native_int_trunc,
                                     L"Return self as an exact int."),
            builtin_intrinsic_method(L"__floor__", native_int_floor,
                                     L"Return self as an exact int."),
            builtin_intrinsic_method(L"__ceil__", native_int_ceil,
                                     L"Return self as an exact int."),
            with_defaults(
                builtin_intrinsic_method(L"__round__", native_int_round,
                                         L"Round self to a given precision."),
                int_pow_defaults.value()),
            builtin_intrinsic_method(L"is_integer", native_int_is_integer,
                                     L"Return True for integers."),
            builtin_intrinsic_method(L"conjugate", native_int_conjugate,
                                     L"Return self as an exact int."),
            builtin_intrinsic_method(L"bit_length", native_int_bit_length,
                                     L"Return the bit length of abs(self)."),
            builtin_intrinsic_method(
                L"bit_count", native_int_bit_count,
                L"Return the number of set bits in abs(self)."),
            with_trusted_handler_resolver<IntBoolResolver>(
                vm, builtin_intrinsic_method(L"__bool__", native_int_bool,
                                             L"Return self != 0.")),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__hash__", native_int_hash,
                                         L"Return hash(self)."),
                resolve_trusted_int_hash_handler),
            builtin_intrinsic_method(L"__eq__",
                                     native_int_compare_operator<IntEqOperator>,
                                     L"Return self == value."),
            builtin_intrinsic_method(L"__ne__",
                                     native_int_compare_operator<IntNeOperator>,
                                     L"Return self != value."),
            builtin_intrinsic_method(L"__lt__",
                                     native_int_compare_operator<IntLtOperator>,
                                     L"Return self < value."),
            builtin_intrinsic_method(L"__le__",
                                     native_int_compare_operator<IntLeOperator>,
                                     L"Return self <= value."),
            builtin_intrinsic_method(L"__gt__",
                                     native_int_compare_operator<IntGtOperator>,
                                     L"Return self > value."),
            builtin_intrinsic_method(L"__ge__",
                                     native_int_compare_operator<IntGeOperator>,
                                     L"Return self >= value."),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__add__",
                    native_int_bigint_binary_operator<IntAddOperator>,
                    L"Return self + value."),
                resolve_trusted_int_bigint_binary_resolver<IntAddOperator,
                                                           IntRAddOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__radd__",
                    native_int_bigint_binary_operator<IntRAddOperator>,
                    L"Return value + self."),
                resolve_trusted_int_bigint_binary_resolver<IntRAddOperator,
                                                           IntAddOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__sub__",
                    native_int_bigint_binary_operator<IntSubOperator>,
                    L"Return self - value."),
                resolve_trusted_int_bigint_binary_resolver<IntSubOperator,
                                                           IntRSubOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rsub__",
                    native_int_bigint_binary_operator<IntRSubOperator>,
                    L"Return value - self."),
                resolve_trusted_int_bigint_binary_resolver<IntRSubOperator,
                                                           IntSubOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__mul__",
                    native_int_bigint_binary_operator<IntMulOperator>,
                    L"Return self * value."),
                resolve_trusted_int_bigint_binary_resolver<IntMulOperator,
                                                           IntRMulOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rmul__",
                    native_int_bigint_binary_operator<IntRMulOperator>,
                    L"Return value * self."),
                resolve_trusted_int_bigint_binary_resolver<IntRMulOperator,
                                                           IntMulOperator>),
            with_trusted_handler_resolver(
                with_defaults(
                    builtin_intrinsic_method(L"__pow__", native_int_ternary_pow,
                                             L"Return pow(self, value, mod)."),
                    int_pow_defaults.value()),
                resolve_trusted_int_pow_resolver),
            with_trusted_handler_resolver(
                with_defaults(builtin_intrinsic_method(
                                  L"__rpow__", native_int_ternary_rpow,
                                  L"Return pow(value, self, mod)."),
                              int_pow_defaults.value()),
                resolve_trusted_int_rpow_resolver),
            with_trusted_handler_resolver<IntTrueDivResolver<false>>(
                vm, builtin_intrinsic_method(
                        L"__truediv__",
                        native_int_true_divide<SMITrueDivOperator,
                                               IntTrueDivOperator>,
                        L"Return self / value.")),
            with_trusted_handler_resolver<IntTrueDivResolver<true>>(
                vm, builtin_intrinsic_method(
                        L"__rtruediv__",
                        native_int_true_divide<SMIRTrueDivOperator,
                                               IntRTrueDivOperator>,
                        L"Return value / self.")),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__floordiv__",
                    native_int_bigint_binary_operator<IntFloorDivOperator>,
                    L"Return self // value."),
                resolve_trusted_int_bigint_binary_resolver<
                    IntFloorDivOperator, IntRFloorDivOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rfloordiv__",
                    native_int_bigint_binary_operator<IntRFloorDivOperator>,
                    L"Return value // self."),
                resolve_trusted_int_bigint_binary_resolver<
                    IntRFloorDivOperator, IntFloorDivOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__mod__",
                    native_int_bigint_binary_operator<IntModOperator>,
                    L"Return self % value."),
                resolve_trusted_int_bigint_binary_resolver<IntModOperator,
                                                           IntRModOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rmod__",
                    native_int_bigint_binary_operator<IntRModOperator>,
                    L"Return value % self."),
                resolve_trusted_int_bigint_binary_resolver<IntRModOperator,
                                                           IntModOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__lshift__",
                    native_int_bigint_binary_operator<IntLShiftOperator>,
                    L"Return self << value."),
                resolve_trusted_int_bigint_binary_resolver<IntLShiftOperator,
                                                           IntRLShiftOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rlshift__",
                    native_int_bigint_binary_operator<IntRLShiftOperator>,
                    L"Return value << self."),
                resolve_trusted_int_bigint_binary_resolver<IntRLShiftOperator,
                                                           IntLShiftOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rshift__",
                    native_int_bigint_binary_operator<IntRShiftOperator>,
                    L"Return self >> value."),
                resolve_trusted_int_bigint_binary_resolver<IntRShiftOperator,
                                                           IntRRShiftOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rrshift__",
                    native_int_bigint_binary_operator<IntRRShiftOperator>,
                    L"Return value >> self."),
                resolve_trusted_int_bigint_binary_resolver<IntRRShiftOperator,
                                                           IntRShiftOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__and__",
                    native_int_bigint_binary_operator<IntAndOperator>,
                    L"Return self & value."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIAndOperator, SMIRAndOperator, IntAndOperator,
                    IntRAndOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rand__",
                    native_int_bigint_binary_operator<IntRAndOperator>,
                    L"Return value & self."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIRAndOperator, SMIAndOperator, IntRAndOperator,
                    IntAndOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__xor__",
                    native_int_bigint_binary_operator<IntXorOperator>,
                    L"Return self ^ value."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIXorOperator, SMIRXorOperator, IntXorOperator,
                    IntRXorOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__rxor__",
                    native_int_bigint_binary_operator<IntRXorOperator>,
                    L"Return value ^ self."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIRXorOperator, SMIXorOperator, IntRXorOperator,
                    IntXorOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__or__", native_int_bigint_binary_operator<IntOrOperator>,
                    L"Return self | value."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIOrOperator, SMIROrOperator, IntOrOperator,
                    IntROrOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__ror__",
                    native_int_bigint_binary_operator<IntROrOperator>,
                    L"Return value | self."),
                resolve_trusted_int_smi_or_bigint_binary_resolver<
                    SMIROrOperator, SMIOrOperator, IntROrOperator,
                    IntOrOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__neg__", native_int_neg,
                                         L"Return -self."),
                resolve_trusted_int_unary_handler<SMINegOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__abs__", native_int_abs,
                                         L"Return abs(self)."),
                resolve_trusted_int_abs_handler),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__pos__", native_int_pos,
                                         L"Return +self."),
                resolve_trusted_int_unary_handler<SMIPosOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__invert__",
                    native_int_bigint_unary_operator<IntInvertOperator>,
                    L"Return ~self."),
                resolve_trusted_int_smi_or_bigint_unary_handler<
                    SMIInvertOperator, IntInvertOperator>),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->int_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    void install_int_helpers(VirtualMachine *vm, ModuleObject *module)
    {
        BuiltinIntrinsicMethod helpers[] = {
            builtin_intrinsic_method(L"_clover_int_to_bytes_preflight",
                                     int_to_bytes_preflight),
            builtin_intrinsic_method(L"_clover_int_to_bytes_impl",
                                     int_to_bytes_impl),
            builtin_intrinsic_method(L"_clover_int_from_bytes_is_little_endian",
                                     int_from_bytes_is_little_endian),
            builtin_intrinsic_method(L"_clover_int_from_bytes_has_bytes_hook",
                                     int_from_bytes_has_bytes_hook),
            builtin_intrinsic_method(L"_clover_int_from_bytes_impl",
                                     int_from_bytes_impl),
        };
        for(const auto &helper: helpers)
        {
            auto function = unwrap_bootstrap_expected(
                vm, make_intrinsic_function(vm, helper), "creating int helper");
            unwrap_bootstrap_expected(
                vm,
                module->set_own_property(
                    vm->get_default_thread(),
                    vm->get_or_create_interned_string_value(helper.name),
                    function.raw_value()),
                "installing int helper");
        }
    }

    void install_int_python_methods(VirtualMachine *vm, ModuleObject *module)
    {
        ThreadState *thread = vm->get_default_thread();
        constexpr DescriptorFlags flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        Value function = module->get_own_property(
            vm->get_or_create_interned_string_value(L"_clover_int_to_bytes"));
        if(!has_native_layout<Function>(function))
            fatal("missing int.to_bytes Python method");
        bool stored = vm->int_class()->define_own_property(
            vm->get_default_thread(),
            vm->get_or_create_interned_string_value(L"to_bytes"), function,
            flags);
        assert(stored);

        Value from_bytes = module->get_own_property(
            vm->get_or_create_interned_string_value(L"_clover_int_from_bytes"));
        if(!has_native_layout<Function>(from_bytes))
            fatal("missing int.from_bytes Python method");
        StackRoot<TValue<ClassMethod>> descriptor(
            thread, vm->get_default_thread()->make_object_value<ClassMethod>(
                        from_bytes));
        if(!vm->int_class()->define_own_property(
               vm->get_default_thread(),
               vm->get_or_create_interned_string_value(L"from_bytes"),
               descriptor.value().raw_value(), flags))
            fatal("installing int.from_bytes classmethod");
        (void)stored;
    }

}  // namespace cl
