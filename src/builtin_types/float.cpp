#include "builtin_types/float.h"
#include "memory/root.h"

#include "builtin_types/bytes.h"
#include "builtin_types/hash.h"
#include "builtin_types/int.h"
#include "builtin_types/module_object.h"
#include "builtin_types/num_parse.h"
#include "builtin_types/str.h"
#include "builtin_types/text_codec.h"
#include "builtin_types/tuple.h"
#include "object_model/class_method.h"
#include "object_model/class_object.h"
#include "object_model/native_function.h"
#include "object_model/shape_key.h"
#include "runtime/ordering_op.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include "util/fixed_wide_string.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <compare>
#include <cstdint>
#include <fmt/format.h>
#include <fmt/xchar.h>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace cl
{
    Value box_float(ThreadState *thread, double value)
    {
        return thread->make_object_value<Float>(value).raw_value();
    }

    std::wstring format_float_value(double value)
    {
        if(std::isnan(value))
        {
            return L"nan";
        }
        if(std::isinf(value))
        {
            return std::signbit(value) ? L"-inf" : L"inf";
        }

        std::string text = fmt::format("{}", value);
        if(text.find_first_of(".eE") == std::string::npos)
        {
            text += ".0";
        }
        return std::wstring(text.begin(), text.end());
    }

    static Value native_float_str(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__str__ expects a float receiver");
        }
        return thread
            ->make_object_value<String>(
                format_float_value(self.get_ptr<Float>()->value()))
            .raw_value();
    }

    static Value native_float_repr(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__repr__ expects a float receiver");
        }
        return thread
            ->make_object_value<String>(
                format_float_value(self.get_ptr<Float>()->value()))
            .raw_value();
    }

    static bool try_get_float_or_smi_or_bool(Value value, double *out)
    {
        if(unlikely((value.as.integer & value_not_smi_or_boolean_mask) == 0))
        {
            Value integer_value;
            integer_value.as.integer =
                value.as.integer & value_boolean_to_integer_mask;
            *out = static_cast<double>(integer_value.get_smi());
            return true;
        }
        if(has_native_layout<Float>(value))
        {
            *out = value.get_ptr<Float>()->value();
            return true;
        }
        return false;
    }

    static double smi_or_bool_as_double(Value value)
    {
        assert((value.as.integer & value_not_smi_or_boolean_mask) == 0);
        Value integer_value;
        integer_value.as.integer =
            value.as.integer & value_boolean_to_integer_mask;
        return static_cast<double>(integer_value.get_smi());
    }

    [[nodiscard]] static Expected<double>
    float_constructor_value(ThreadState *thread, Value input)
    {
        double value;
        if(try_get_float_or_smi_or_bool(input, &value))
        {
            return Expected<double>::ok(value);
        }
        if(has_native_layout<BigInt>(input))
        {
            return bigint_to_double(thread, input.get_ptr<BigInt>()->view());
        }
        std::optional<double> parsed;
        if(has_native_layout<String>(input))
        {
            parsed = try_parse_float(
                string_view(TValue<String>::from_value_assumed(input)));
        }
        else if(has_native_layout<Bytes>(input))
        {
            auto bytes = bytes_view(TValue<Bytes>::from_value_assumed(input));
            parsed = try_parse_float(std::string_view(
                reinterpret_cast<const char *>(bytes.data()), bytes.size()));
        }
        else
        {
            return Expected<double>::raise_exception(
                thread, L"TypeError",
                L"float conversion is only implemented for float, "
                L"int, bool, str and bytes");
        }
        if(!parsed)
        {
            return Expected<double>::raise_exception(
                thread, L"ValueError", L"could not convert string to float");
        }
        return Expected<double>::ok(*parsed);
    }

    [[nodiscard]] NOINLINE static Value
    float_new_subclass_slow(ThreadState *thread, Value cls_value, Value input)
    {
        if(!has_native_layout<ClassObject>(cls_value))
        {
            TValue<String> name = thread->class_of_value(cls_value)->get_name();
            std::wstring message =
                L"float.__new__(X): X is not a type object (";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message += L")";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        TValue<ClassObject> cls =
            TValue<ClassObject>::from_value_assumed(cls_value);
        if(!is_subclass_of(cls.extract(), thread->get_machine()->float_class()))
        {
            TValue<String> name = cls.extract()->get_name();
            std::wstring class_name(name.extract()->data,
                                    size_t(name.extract()->count.extract()));
            std::wstring message = L"float.__new__(" + class_name + L"): " +
                                   class_name + L" is not a subtype of float";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        assert(cls.extract()->instance_native_layout_id() ==
               NativeLayoutId::Float);
        assert(cls.extract()->get_instance_inline_slot_capacity() == 0);
        double value = CL_TRY(float_constructor_value(thread, input));
        return thread->make_internal_value<Float>(cls.extract(), value)
            .raw_value();
    }

    [[nodiscard]] static Value native_float_new(ThreadState *thread,
                                                Value cls_value, Value input)
    {
        if(cls_value != Value::from_oop(thread->get_machine()->float_class()))
        {
            return float_new_subclass_slow(thread, cls_value, input);
        }
        if(has_native_layout<Float>(input) &&
           input.get_ptr<Float>()->get_shape()->get_class() ==
               thread->get_machine()->float_class())
        {
            return input;
        }
        double value = CL_TRY(float_constructor_value(thread, input));
        return box_float(thread, value);
    }

    [[nodiscard]] static Value native_float_float(ThreadState *thread,
                                                  Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__float__ expects a float receiver");
        }
        Float *number = self.get_ptr<Float>();
        if(number->get_shape()->get_class() ==
           thread->get_machine()->float_class())
        {
            return self;
        }
        return box_float(thread, number->value());
    }

    [[nodiscard]] static Value native_float_int(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__int__ expects a float receiver");
        }
        return CL_TRY(
            int_value_from_double(thread, self.get_ptr<Float>()->value()));
    }

    [[nodiscard]] static Value native_float_trunc(ThreadState *thread,
                                                  Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__trunc__ expects a float receiver");
        }
        return CL_TRY(
            int_value_from_double(thread, self.get_ptr<Float>()->value()));
    }

    [[nodiscard]] static Value native_float_floor(ThreadState *thread,
                                                  Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__floor__ expects a float receiver");
        }
        return CL_TRY(int_value_from_double(
            thread, std::floor(self.get_ptr<Float>()->value())));
    }

    [[nodiscard]] static Value native_float_ceil(ThreadState *thread,
                                                 Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__ceil__ expects a float receiver");
        }
        return CL_TRY(int_value_from_double(
            thread, std::ceil(self.get_ptr<Float>()->value())));
    }

    struct FloatBinaryRatio
    {
        int64_t significand;
        int exponent;
    };

    static FloatBinaryRatio finite_float_binary_ratio(double value)
    {
        static_assert(FLT_RADIX == 2 && DBL_MANT_DIG == 53 &&
                      DBL_MAX_EXP == 1024);
        static_assert(value_smi_max >= (int64_t{1} << DBL_MANT_DIG) - 1);
        int exponent;
        double fraction = std::frexp(value, &exponent);
        int64_t significand =
            static_cast<int64_t>(std::ldexp(fraction, DBL_MANT_DIG));
        if(significand == 0)
        {
            return {0, 0};
        }
        exponent -= DBL_MANT_DIG;
        // Reduce before constructing either integer, including for subnormals.
        while(significand % 2 == 0)
        {
            significand /= 2;
            ++exponent;
        }
        return {significand, exponent};
    }

    static double round_to_integral_even(double value)
    {
        double rounded = std::round(value);
        if(std::fabs(value - rounded) == 0.5)
        {
            return 2.0 * std::round(value / 2.0);
        }
        return rounded;
    }

    [[nodiscard]] static Expected<double>
    round_float_decimal(ThreadState *thread, double value, int ndigits)
    {
        const FloatBinaryRatio ratio = finite_float_binary_ratio(value);
        SmiViewStorage binary_storage;
        StackRoot<> numerator(thread, Value::from_smi(ratio.significand));
        StackRoot<> denominator(thread, Value::from_smi(1));
        if(ratio.exponent > 0)
        {
            numerator = CL_TRY(bigint_lshift(
                thread, smi_bigint_view(ratio.significand, &binary_storage),
                uint64_t(ratio.exponent)));
        }
        else if(ratio.exponent < 0)
        {
            denominator = CL_TRY(
                bigint_lshift(thread, smi_bigint_view(1, &binary_storage),
                              uint64_t(-ratio.exponent)));
        }

        // Scale the exact ratio before rounding the quotient. Binary64
        // multiplication can change which side of a decimal tie value is on.
        StackRoot<> power(
            thread, CL_TRY(bigint_pow10(thread, uint64_t(std::abs(ndigits)))));
        SmiViewStorage numerator_storage;
        SmiViewStorage denominator_storage;
        SmiViewStorage power_storage;
        if(ndigits > 0)
        {
            numerator = CL_TRY(bigint_mul(
                thread,
                exact_int_value_bigint_view(numerator.value(),
                                            &numerator_storage),
                exact_int_value_bigint_view(power.value(), &power_storage)));
        }
        else
        {
            denominator = CL_TRY(bigint_mul(
                thread,
                exact_int_value_bigint_view(denominator.value(),
                                            &denominator_storage),
                exact_int_value_bigint_view(power.value(), &power_storage)));
        }

        Value quotient = CL_TRY(bigint_nearest_quotient(
            thread,
            exact_int_value_bigint_view(numerator.value(), &numerator_storage),
            exact_int_value_bigint_view(denominator.value(),
                                        &denominator_storage)));
        SmiViewStorage quotient_storage;
        if(ndigits > 0)
        {
            return bigint_true_divide(
                thread,
                exact_int_value_bigint_view(quotient, &quotient_storage),
                exact_int_value_bigint_view(power.value(), &power_storage));
        }
        Value multiple = CL_TRY(bigint_mul(
            thread, exact_int_value_bigint_view(quotient, &quotient_storage),
            exact_int_value_bigint_view(power.value(), &power_storage)));
        SmiViewStorage multiple_storage;
        return bigint_to_double(
            thread, exact_int_value_bigint_view(multiple, &multiple_storage));
    }

    [[nodiscard]] static Value native_float_round(ThreadState *thread,
                                                  Value self, Value ndigits)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__round__ expects a float receiver");
        }
        double value = self.get_ptr<Float>()->value();
        if(ndigits.is_none())
        {
            return CL_TRY(
                int_value_from_double(thread, round_to_integral_even(value)));
        }
        if(!is_intlike_value(ndigits))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"ndigits must be an integer");
        }
        if(!std::isfinite(value) || value == 0.0)
        {
            return box_float(thread, value);
        }

        // Beyond these decimal precisions, every binary64 rounds back to
        // itself at the fine end and to signed zero at the coarse end.
        constexpr int max_precision = 323;
        constexpr int min_precision = -308;
        constexpr size_t precision_bits = std::bit_width(
            static_cast<unsigned>(std::max(max_precision, -min_precision)));
        static_assert(DBL_MANT_DIG == 53 && DBL_MIN_EXP == -1021 &&
                      DBL_MAX_EXP == 1024);
        SmiViewStorage precision_storage;
        ConstBigIntView precision =
            intlike_value_bigint_view(ndigits, &precision_storage);
        if(bigint_abs_bit_length(precision) > precision_bits)
        {
            return box_float(thread, precision.signum > 0
                                         ? value
                                         : std::copysign(0.0, value));
        }
        int digits =
            static_cast<int>(CL_TRY(bigint_to_int64(thread, precision)));
        if(digits > max_precision || (digits > 0 && std::trunc(value) == value))
        {
            return box_float(thread, value);
        }
        if(digits < min_precision)
        {
            return box_float(thread, std::copysign(0.0, value));
        }
        if(digits == 0)
        {
            return box_float(thread, round_to_integral_even(value));
        }
        return box_float(
            thread,
            std::copysign(CL_TRY(round_float_decimal(thread, value, digits)),
                          value));
    }

    [[nodiscard]] static Value native_float_conjugate(ThreadState *thread,
                                                      Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.conjugate expects a float receiver");
        }
        Float *number = self.get_ptr<Float>();
        if(number->get_shape()->get_class() ==
           thread->get_machine()->float_class())
        {
            return self;
        }
        return box_float(thread, number->value());
    }

    [[nodiscard]] static Value native_float_is_integer(ThreadState *thread,
                                                       Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.is_integer expects a float receiver");
        }
        double value = self.get_ptr<Float>()->value();
        return std::isfinite(value) && std::trunc(value) == value
                   ? Value::True()
                   : Value::False();
    }

    [[nodiscard]] static Value native_float_hex(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.hex expects a float receiver");
        }

        static_assert(std::numeric_limits<double>::is_iec559 &&
                      DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024);
        constexpr int fraction_bits = 52;
        constexpr int exponent_mask = 0x7ff;
        constexpr int exponent_bias = 1023;
        uint64_t bits = std::bit_cast<uint64_t>(self.get_ptr<Float>()->value());
        bool negative = (bits >> 63) != 0;
        int biased_exponent =
            static_cast<int>((bits >> fraction_bits) & exponent_mask);
        uint64_t fraction = bits & ((uint64_t{1} << fraction_bits) - 1);

        if(biased_exponent == exponent_mask)
        {
            const wchar_t *text = L"nan";
            if(fraction == 0)
            {
                text = negative ? L"-inf" : L"inf";
            }
            return thread->make_object_value<String>(text).raw_value();
        }
        if(biased_exponent == 0 && fraction == 0)
        {
            const wchar_t *text = negative ? L"-0x0.0p+0" : L"0x0.0p+0";
            return thread->make_object_value<String>(text).raw_value();
        }

        // Subnormals have no implicit leading 1 and use the minimum normal
        // exponent. The 52 fraction bits give exactly 13 hexadecimal digits.
        bool normal = biased_exponent != 0;
        int exponent = (normal ? biased_exponent : 1) - exponent_bias;
        // The longest form includes both signs and a four-digit exponent.
        wchar_t text[24];
        auto result = fmt::format_to_n(
            text, std::size(text), L"{}0x{}.{:013x}p{:+d}",
            negative ? L"-" : L"", normal ? 1 : 0, fraction, exponent);
        assert(result.size <= std::size(text));
        return thread
            ->make_object_value<String>(std::wstring_view(text, result.out))
            .raw_value();
    }

    static int float_hex_digit(wchar_t ch)
    {
        if(ch >= L'0' && ch <= L'9')
            return ch - L'0';
        ch |= 0x20;
        return ch >= L'a' && ch <= L'f' ? ch - L'a' + 10 : -1;
    }

    static bool float_hex_space(wchar_t ch)
    {
        return ch == L' ' || (ch >= L'\t' && ch <= L'\r');
    }

    static bool consume_float_hex_word(std::wstring_view &text,
                                       std::wstring_view word)
    {
        if(text.size() < word.size())
            return false;
        for(size_t i = 0; i < word.size(); ++i)
            if((text[i] | 0x20) != word[i])
                return false;
        text.remove_prefix(word.size());
        return true;
    }

    // 'leading' contains at least the first 54 bits whenever there are bits
    // beyond it. 'sticky' records whether any of those omitted bits are set.
    static std::optional<uint64_t>
    round_float_hex_magnitude(uint64_t leading, bool sticky, int64_t top)
    {
        if(leading == 0 || top < -1075)
            return uint64_t{0};
        if(top > 1023)
            return std::nullopt;

        constexpr uint64_t hidden_bit = uint64_t{1} << 52;
        const int width = static_cast<int>(std::bit_width(leading));
        // Keep 53 bits for a normal result. Subnormals round to units of
        // 2**-1074, including keeping zero bits at the midpoint below it.
        const int keep = static_cast<int>(std::min<int64_t>(53, top + 1075));
        uint64_t significand;
        if(width <= keep)
        {
            significand = leading << (keep - width);
        }
        else
        {
            const int discard = width - keep;
            const uint64_t halfway = uint64_t{1} << (discard - 1);
            const uint64_t remainder = leading & ((halfway << 1) - 1);
            significand = leading >> discard;
            if(remainder > halfway ||
               (remainder == halfway && (sticky || (significand & 1))))
                ++significand;
        }

        // The subnormal carry into the hidden bit encodes the smallest
        // normal directly. Normal carries advance the biased exponent.
        if(top < -1022)
            return significand;
        if(significand == (hidden_bit << 1))
        {
            significand >>= 1;
            if(++top > 1023)
                return std::nullopt;
        }
        return (uint64_t(top + 1023) << 52) | (significand - hidden_bit);
    }

    [[nodiscard]] static Value float_fromhex_error(ThreadState *thread,
                                                   TValue<String> source,
                                                   const wchar_t *type,
                                                   const wchar_t *message)
    {
        // CPython checks UTF-8 encodability before syntax or range errors.
        // A successful parse consumes only ASCII, so check only on failure.
        for(wchar_t ch: string_view(source))
            if(ch >= 0xd800 && ch <= 0xdfff)
                return encode_string(thread, source, CL_CODEC_UTF8);
        return thread->set_pending_builtin_exception_string(type, message);
    }

    [[nodiscard]] static Value native_float_fromhex(ThreadState *thread,
                                                    Value input)
    {
        auto source = CL_TRY(TValue<String>::from_value_or_raise(
            thread, input, L"TypeError",
            L"bad argument type for built-in operation"));
        auto invalid = [&]() -> Value {
            return float_fromhex_error(
                thread, source, L"ValueError",
                L"invalid hexadecimal floating-point string");
        };
        std::wstring_view text = string_view(source);
        // Saturation must leave enough room for the coefficient's entire
        // radix-point adjustment, even for long, nearly cancelling inputs.
        static_assert(std::numeric_limits<double>::is_iec559 &&
                      DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024);
        static_assert(value_smi_max <= (INT64_MAX - 2048) / 8);
        const int64_t exponent_limit = 4 * int64_t(text.size()) + 2048;
        while(!text.empty() && float_hex_space(text.front()))
            text.remove_prefix(1);
        const bool negative = text.starts_with(L'-');
        if(negative || text.starts_with(L'+'))
            text.remove_prefix(1);

        uint64_t magnitude;
        if(consume_float_hex_word(text, L"infinity") ||
           consume_float_hex_word(text, L"inf"))
        {
            magnitude = std::bit_cast<uint64_t>(
                std::numeric_limits<double>::infinity());
        }
        else if(consume_float_hex_word(text, L"nan"))
        {
            magnitude = std::bit_cast<uint64_t>(
                std::numeric_limits<double>::quiet_NaN());
        }
        else
        {
            if(text.starts_with(L"0x") || text.starts_with(L"0X"))
                text.remove_prefix(2);

            bool point_seen = false;
            int64_t digits = 0;
            int64_t integer_digits = 0;
            int64_t leading_zeros = 0;
            uint64_t leading = 0;
            bool sticky = false;
            int first_digit_width = 0;
            while(!text.empty())
            {
                wchar_t ch = text.front();
                if(ch == L'.' && !point_seen)
                {
                    point_seen = true;
                    text.remove_prefix(1);
                    continue;
                }
                int digit = float_hex_digit(ch);
                if(digit < 0)
                    break;
                text.remove_prefix(1);
                ++digits;
                if(!point_seen)
                    ++integer_digits;
                if(leading == 0)
                {
                    if(digit == 0)
                        ++leading_zeros;
                    else
                    {
                        leading = uint64_t(digit);
                        first_digit_width =
                            static_cast<int>(std::bit_width(leading));
                    }
                }
                else if(leading < (uint64_t{1} << 53))
                    leading = (leading << 4) | uint64_t(digit);
                else
                    sticky |= digit != 0;
            }
            if(digits == 0)
                return invalid();

            int64_t exponent = 0;
            if(text.starts_with(L'p') || text.starts_with(L'P'))
            {
                text.remove_prefix(1);
                const bool negative_exponent = text.starts_with(L'-');
                if(negative_exponent || text.starts_with(L'+'))
                    text.remove_prefix(1);
                if(text.empty() || text.front() < L'0' || text.front() > L'9')
                    return invalid();
                while(!text.empty() && text.front() >= L'0' &&
                      text.front() <= L'9')
                {
                    int digit = text.front() - L'0';
                    exponent = exponent > (exponent_limit - digit) / 10
                                   ? exponent_limit
                                   : 10 * exponent + digit;
                    text.remove_prefix(1);
                }
                if(negative_exponent)
                    exponent = -exponent;
            }
            const int64_t top = exponent +
                                4 * (integer_digits - leading_zeros - 1) +
                                first_digit_width - 1;
            auto rounded = round_float_hex_magnitude(leading, sticky, top);
            if(!rounded)
                return float_fromhex_error(
                    thread, source, L"OverflowError",
                    L"hexadecimal value too large to represent as a float");
            magnitude = *rounded;
        }

        while(!text.empty() && float_hex_space(text.front()))
            text.remove_prefix(1);
        if(!text.empty())
            return invalid();
        const uint64_t sign = uint64_t(negative) << 63;
        return box_float(
            thread,
            std::bit_cast<double>((magnitude & ~(uint64_t{1} << 63)) | sign));
    }

    [[nodiscard]] static Value
    native_float_as_integer_ratio(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"float.as_integer_ratio expects a float receiver");
        }
        StackRoot<TValue<Float>> receiver(
            thread, TValue<Float>::from_value_assumed(self));
        double value = receiver.extract()->value();
        if(std::isnan(value))
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"cannot convert NaN to integer ratio");
        }
        if(std::isinf(value))
        {
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"cannot convert Infinity to integer ratio");
        }

        const auto [significand, exponent] = finite_float_binary_ratio(value);

        StackRoot<Value> numerator(
            thread, CL_TRY(int_value_from_int64(thread, significand)));
        StackRoot<Value> denominator(thread,
                                     CL_TRY(int_value_from_uint64(thread, 1)));
        SmiViewStorage storage;
        // The reduced significand fits an SMI. Only stack-backed digit views
        // enter allocating helpers; no borrowed heap digits survive allocation.
        if(exponent > 0)
        {
            numerator = CL_TRY(
                bigint_lshift(thread, smi_bigint_view(significand, &storage),
                              uint64_t(exponent)));
        }
        else if(exponent < 0)
        {
            denominator = CL_TRY(bigint_lshift(
                thread, smi_bigint_view(1, &storage), uint64_t(-exponent)));
        }
        TValue<Tuple> result = thread->make_object_value<Tuple>(2);
        result.extract()->initialize_item_unchecked(thread, 0,
                                                    numerator.value());
        result.extract()->initialize_item_unchecked(thread, 1,
                                                    denominator.value());
        return result.raw_value();
    }

    // Both payloads are validated by the caller. No conversion of the integer
    // to double is allowed: that can discard the bits that decide equality.
    static bool float_equals_intlike(double number, Value integer)
    {
        assert(is_intlike_value(integer));
        if(!std::isfinite(number) || std::trunc(number) != number)
        {
            return false;
        }
        SmiViewStorage integer_storage;
        ConstBigIntView integer_view =
            intlike_value_bigint_view(integer, &integer_storage);
        signum_t sign = number == 0.0 ? 0 : (number < 0.0 ? -1 : 1);
        if(sign != integer_view.signum)
        {
            return false;
        }
        if(sign == 0)
        {
            return true;
        }

        static_assert(std::numeric_limits<double>::radix == 2);
        static_assert(std::numeric_limits<double>::digits == 53);
        static_assert(std::numeric_limits<double>::max_exponent == 1024);
        int exponent;
        double fraction = std::frexp(std::fabs(number), &exponent);
        if(bigint_abs_bit_length(integer_view) != size_t(exponent))
        {
            return false;
        }
        if(exponent <= 53)
        {
            SmiViewStorage number_storage;
            return compare_bigint_abs(
                       integer_view,
                       smi_bigint_view(static_cast<int64_t>(std::fabs(number)),
                                       &number_storage)) == 0;
        }

        // An integral binary64 needs at most 1024 bits. Expand its 53-bit
        // significand into stack-backed base-2**32 digits, including the zero
        // low digits implied by the exponent. Borrowed views cannot escape.
        std::array<digit_t, 1024 / kDigitBits> digits{};
        uint64_t significand = static_cast<uint64_t>(std::ldexp(fraction, 53));
        unsigned shift = unsigned(exponent - 53);
        size_t index = shift / kDigitBits;
        unsigned offset = shift % kDigitBits;
        digits[index++] = static_cast<digit_t>(significand << offset);
        significand >>= kDigitBits - offset;
        while(significand != 0)
        {
            digits[index++] = static_cast<digit_t>(significand);
            significand >>= kDigitBits;
        }
        return compare_bigint_abs(
                   integer_view, ConstBigIntView{index, 1, digits.data()}) == 0;
    }

    // Caller validates the payload. Views borrow stack or integer storage and
    // never escape; comparing cannot allocate, raise, or invoke Python methods.
    static std::partial_ordering compare_float_intlike(double number,
                                                       Value integer)
    {
        assert(is_intlike_value(integer));
        if(std::isnan(number))
            return std::partial_ordering::unordered;
        if(std::isinf(number))
            return number < 0 ? std::partial_ordering::less
                              : std::partial_ordering::greater;

        SmiViewStorage integer_storage;
        ConstBigIntView view =
            intlike_value_bigint_view(integer, &integer_storage);
        signum_t sign = number == 0.0 ? 0 : (number < 0.0 ? -1 : 1);
        if(sign != view.signum)
            return sign <=> view.signum;
        if(sign == 0)
            return std::partial_ordering::equivalent;

        static_assert(std::numeric_limits<double>::radix == 2);
        static_assert(std::numeric_limits<double>::digits == 53);
        static_assert(std::numeric_limits<double>::max_exponent == 1024);
        double magnitude = std::fabs(number);
        int exponent;
        double fraction = std::frexp(magnitude, &exponent);
        size_t integer_bits = bigint_abs_bit_length(view);
        int comparison;
        if(exponent <= 0 || size_t(exponent) < integer_bits)
            comparison = -1;
        else if(size_t(exponent) > integer_bits)
            comparison = 1;
        else if(exponent <= 53)
        {
            // The truncated magnitude fits exactly; a fractional remainder
            // breaks a tie with the integer toward the larger magnitude.
            int64_t truncated = static_cast<int64_t>(magnitude);
            SmiViewStorage number_storage;
            comparison = compare_bigint_abs(
                smi_bigint_view(truncated, &number_storage), view);
            if(comparison == 0 && magnitude != double(truncated))
                comparison = 1;
        }
        else
        {
            // Binary64 has no fractional bits here. Expand at most 1024 bits,
            // including low zero digits, without converting the integer.
            std::array<digit_t, 1024 / kDigitBits> digits{};
            uint64_t significand =
                static_cast<uint64_t>(std::ldexp(fraction, 53));
            unsigned shift = unsigned(exponent - 53);
            size_t index = shift / kDigitBits;
            unsigned offset = shift % kDigitBits;
            digits[index++] = static_cast<digit_t>(significand << offset);
            significand >>= kDigitBits - offset;
            while(significand != 0)
            {
                digits[index++] = static_cast<digit_t>(significand);
                significand >>= kDigitBits;
            }
            comparison = compare_bigint_abs(
                ConstBigIntView{index, 1, digits.data()}, view);
        }
        if(sign < 0)
            comparison = -comparison;
        return comparison <=> 0;
    }

    static Value float_add(ThreadState *thread, double left, double right)
    {
        return thread->make_object_value<Float>(left + right).raw_value();
    }

    static Value float_subtract(ThreadState *thread, double left, double right)
    {
        return thread->make_object_value<Float>(left - right).raw_value();
    }

    static Value float_reverse_subtract(ThreadState *thread, double left,
                                        double right)
    {
        return thread->make_object_value<Float>(right - left).raw_value();
    }

    static Value float_multiply(ThreadState *thread, double left, double right)
    {
        return thread->make_object_value<Float>(left * right).raw_value();
    }

    // The exponent has already been converted to a finite double.
    static bool float_is_odd_integer(double exponent)
    {
        return std::fmod(std::abs(exponent), 2.0) == 1.0;
    }

    FloatPowerResult float_power_unboxed(double base, double exponent)
    {
        if(exponent == 0.0)
            return {1.0};
        if(std::isnan(base))
            return {base};
        if(base == 1.0)
            return {1.0};
        if(std::isnan(exponent))
            return {exponent};

        const double magnitude = std::abs(base);
        if(std::isinf(exponent))
        {
            if(magnitude == 1.0)
                return {1.0};
            const bool grows = (magnitude > 1.0) == (exponent > 0.0);
            return {grows ? std::abs(exponent) : 0.0};
        }
        if(std::isinf(base))
        {
            const double result = exponent > 0.0 ? magnitude : 0.0;
            return {float_is_odd_integer(exponent) ? std::copysign(result, base)
                                                   : result};
        }
        if(base == 0.0)
        {
            if(exponent < 0.0)
                return {.status = FloatPowerStatus::ZeroToNegativePower};
            return {float_is_odd_integer(exponent) ? base : 0.0};
        }

        if(base < 0.0 && exponent != std::trunc(exponent))
            return {.status = FloatPowerStatus::ComplexResult};

        const double result =
            magnitude == 1.0 ? 1.0 : std::pow(magnitude, exponent);
        if(std::isinf(result))
            return {.status = FloatPowerStatus::Overflow};
        // Integer operands have already been rounded by the float adapters.
        const bool negate = base < 0.0 && float_is_odd_integer(exponent);
        return {negate ? -result : result};
    }

    [[nodiscard]] static Value float_power(ThreadState *thread, double base,
                                           double exponent)
    {
        const FloatPowerResult result = float_power_unboxed(base, exponent);
        switch(result.status)
        {
            case FloatPowerStatus::Success:
                return box_float(thread, result.value);
            case FloatPowerStatus::ZeroToNegativePower:
                return thread->set_pending_builtin_exception_string(
                    L"ZeroDivisionError", L"zero to a negative power");
            case FloatPowerStatus::ComplexResult:
                return thread->set_pending_builtin_exception_string(
                    L"NotImplementedError",
                    L"complex power results are unsupported");
            case FloatPowerStatus::Overflow:
                return thread->set_pending_builtin_exception_string(
                    L"OverflowError", L"float power result too large");
        }
        __builtin_unreachable();
    }

    [[nodiscard]] static Value float_reverse_power(ThreadState *thread,
                                                   double left, double right)
    {
        return float_power(thread, right, left);
    }

    static Value float_zero_division_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"ZeroDivisionError", L"division by zero");
    }

    struct FloatDivModResult
    {
        double quotient;
        double remainder;
    };

    static FloatDivModResult float_divmod(double left, double right)
    {
        double remainder = std::fmod(left, right);
        double quotient = (left - remainder) / right;

        if(remainder != 0.0)
        {
            if((right < 0.0) != (remainder < 0.0))
            {
                remainder += right;
                quotient -= 1.0;
            }
        }
        else
        {
            remainder = std::copysign(0.0, right);
        }

        double floored_quotient;
        if(quotient != 0.0)
        {
            floored_quotient = std::floor(quotient);
            if(quotient - floored_quotient > 0.5)
            {
                floored_quotient += 1.0;
            }
        }
        else
        {
            floored_quotient = std::copysign(0.0, left / right);
        }
        return {floored_quotient, remainder};
    }

    static Value float_true_divide(ThreadState *thread, double left,
                                   double right)
    {
        if(unlikely(right == 0.0))
        {
            return float_zero_division_error(thread);
        }
        return thread->make_object_value<Float>(left / right).raw_value();
    }

    static Value float_reverse_true_divide(ThreadState *thread, double left,
                                           double right)
    {
        if(unlikely(left == 0.0))
        {
            return float_zero_division_error(thread);
        }
        return thread->make_object_value<Float>(right / left).raw_value();
    }

    static Value float_floor_divide(ThreadState *thread, double left,
                                    double right)
    {
        if(unlikely(right == 0.0))
        {
            return float_zero_division_error(thread);
        }
        return thread
            ->make_object_value<Float>(float_divmod(left, right).quotient)
            .raw_value();
    }

    static Value float_reverse_floor_divide(ThreadState *thread, double left,
                                            double right)
    {
        if(unlikely(left == 0.0))
        {
            return float_zero_division_error(thread);
        }
        return thread
            ->make_object_value<Float>(float_divmod(right, left).quotient)
            .raw_value();
    }

    static Value float_modulo_result(ThreadState *thread, double left,
                                     double right)
    {
        if(unlikely(right == 0.0))
        {
            return float_zero_division_error(thread);
        }

        return thread
            ->make_object_value<Float>(float_divmod(left, right).remainder)
            .raw_value();
    }

    static Value float_modulo(ThreadState *thread, double left, double right)
    {
        return float_modulo_result(thread, left, right);
    }

    static Value float_reverse_modulo(ThreadState *thread, double left,
                                      double right)
    {
        return float_modulo_result(thread, right, left);
    }

    static Value float_negate(ThreadState *thread, double value)
    {
        return thread->make_object_value<Float>(-value).raw_value();
    }

    static Value float_abs(ThreadState *thread, double value)
    {
        return thread->make_object_value<Float>(std::fabs(value)).raw_value();
    }

    using FloatBinaryFunction = Value (*)(ThreadState *, double, double);

    template <typename Operation, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics>
    struct FloatBinaryHandlers;

    template <FloatBinaryFunction Function, FixedWideString ReceiverError>
    struct FloatBinaryOperation
    {
        using Self = FloatBinaryOperation<Function, ReceiverError>;

        static constexpr auto function = Function;
        static constexpr auto receiver_error = ReceiverError;

        [[nodiscard]] static Value native(ThreadState *thread, Value self,
                                          Value other)
        {
            if(!has_native_layout<Float>(self))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", ReceiverError.c_str());
            }

            double right;
            if(!try_get_float_or_smi_or_bool(other, &right))
            {
                auto *integer = try_native_cast<BigInt>(other);
                if(integer == nullptr)
                    return Value::NotImplemented();
                Expected<double> converted =
                    bigint_to_double(thread, integer->view());
                if(converted.has_exception())
                    return Value::exception_marker();
                right = converted.value();
            }
            return Function(thread, self.get_ptr<Float>()->value(), right);
        }

        template <TrustedHandlerEffects Effects,
                  TrustedHandlerSemantics Semantics>
        using Handlers = FloatBinaryHandlers<Self, Effects, Semantics>;
    };

    enum class FloatBinaryAdaptation
    {
        FloatFloat,
        FloatIntlike,
        IntlikeFloat,
        FloatBigInt,
        BigIntFloat,
    };

    template <FloatBinaryFunction Function, FloatBinaryAdaptation Adaptation>
    [[nodiscard]] static Value
    trusted_adapted_float_binary_operation(ThreadState *thread, Value left,
                                           Value right)
    {
        if constexpr(Adaptation == FloatBinaryAdaptation::FloatFloat)
        {
            return Function(thread, left.get_ptr<Float>()->value(),
                            right.get_ptr<Float>()->value());
        }
        else if constexpr(Adaptation == FloatBinaryAdaptation::FloatIntlike)
        {
            return Function(thread, left.get_ptr<Float>()->value(),
                            smi_or_bool_as_double(right));
        }
        else if constexpr(Adaptation == FloatBinaryAdaptation::IntlikeFloat)
        {
            return Function(thread, smi_or_bool_as_double(left),
                            right.get_ptr<Float>()->value());
        }
        else
        {
            constexpr bool float_first =
                Adaptation == FloatBinaryAdaptation::FloatBigInt;
            static_assert(float_first ||
                          Adaptation == FloatBinaryAdaptation::BigIntFloat);
            Value integer = float_first ? right : left;
            Value number = float_first ? left : right;
            Expected<double> converted =
                bigint_to_double(thread, native_cast<BigInt>(integer)->view());
            if(converted.has_exception())
                return Value::exception_marker();
            double value = native_cast<Float>(number)->value();
            return float_first ? Function(thread, value, converted.value())
                               : Function(thread, converted.value(), value);
        }
    }

    template <typename Operation, FloatBinaryAdaptation Adaptation,
              TrustedHandlerEffects Effects, TrustedHandlerSemantics Semantics>
    struct FloatBinaryHandler
        : TrustedHandlerDefinition<trusted_adapted_float_binary_operation<
                                       Operation::function, Adaptation>,
                                   Effects, Semantics>
    {
    };

    template <typename Operation, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics>
    struct FloatBinaryHandlers
    {
        using FloatFloat =
            FloatBinaryHandler<Operation, FloatBinaryAdaptation::FloatFloat,
                               Effects, Semantics>;
        using FloatIntlike =
            FloatBinaryHandler<Operation, FloatBinaryAdaptation::FloatIntlike,
                               Effects, Semantics>;
        using IntlikeFloat =
            FloatBinaryHandler<Operation, FloatBinaryAdaptation::IntlikeFloat,
                               Effects, Semantics>;
        using FloatBigInt =
            FloatBinaryHandler<Operation, FloatBinaryAdaptation::FloatBigInt,
                               Effects | TrustedHandlerEffects::MayRaise,
                               Semantics>;
        using BigIntFloat =
            FloatBinaryHandler<Operation, FloatBinaryAdaptation::BigIntFloat,
                               Effects | TrustedHandlerEffects::MayRaise,
                               Semantics>;
    };

    using FloatUnaryFunction = Value (*)(ThreadState *, double);

    template <typename Operation, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics>
    struct FloatUnaryHandler;

    template <FloatUnaryFunction Function, FixedWideString ReceiverError>
    struct FloatUnaryOperation
    {
        using Self = FloatUnaryOperation<Function, ReceiverError>;

        static constexpr auto function = Function;

        static Value native(ThreadState *thread, Value self)
        {
            if(!has_native_layout<Float>(self))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", ReceiverError.c_str());
            }
            return Function(thread, self.get_ptr<Float>()->value());
        }

        template <TrustedHandlerEffects Effects,
                  TrustedHandlerSemantics Semantics>
        using Handler = FloatUnaryHandler<Self, Effects, Semantics>;
    };

    template <FloatUnaryFunction Function>
    static Value trusted_adapted_float_unary_operation(ThreadState *thread,
                                                       Value value)
    {
        return Function(thread, value.get_ptr<Float>()->value());
    }

    template <typename Operation, TrustedHandlerEffects Effects,
              TrustedHandlerSemantics Semantics>
    struct FloatUnaryHandler
        : TrustedHandlerDefinition<
              trusted_adapted_float_unary_operation<Operation::function>,
              Effects, Semantics>
    {
    };

    static bool is_smi_or_bool_shape_key(ShapeKey key)
    {
        return key == ShapeKey::from_value(Value::from_smi(0)) ||
               key == ShapeKey::from_value(Value::False());
    }

    template <typename NormalHandlers, typename ReflectedHandlers>
    class FloatBinaryResolver final
        : public TrustedHandlerResolverBase<
              typename NormalHandlers::FloatFloat,
              typename NormalHandlers::FloatIntlike,
              typename NormalHandlers::IntlikeFloat,
              typename NormalHandlers::FloatBigInt,
              typename NormalHandlers::BigIntFloat,
              typename ReflectedHandlers::FloatFloat,
              typename ReflectedHandlers::FloatIntlike,
              typename ReflectedHandlers::IntlikeFloat,
              typename ReflectedHandlers::FloatBigInt,
              typename ReflectedHandlers::BigIntFloat>
    {
        template <typename Handlers>
        static TrustedResolution resolve_handlers(VirtualMachine *vm,
                                                  ShapeKey operand0_key,
                                                  ShapeKey operand1_key)
        {
            using FloatFloat = typename Handlers::FloatFloat;
            using FloatIntlike = typename Handlers::FloatIntlike;
            using IntlikeFloat = typename Handlers::IntlikeFloat;

            ShapeKey float_key = ShapeKey::from_shape(
                vm->float_class()->get_instance_root_shape());
            ShapeKey bigint_key = ShapeKey::from_shape(
                vm->int_class()->get_instance_root_shape());
            if(operand0_key == float_key)
            {
                if(operand1_key == float_key)
                {
                    return FloatFloat::resolution();
                }
                if(is_smi_or_bool_shape_key(operand1_key))
                {
                    return FloatIntlike::resolution();
                }
                if(operand1_key == bigint_key)
                    return Handlers::FloatBigInt::resolution();
            }
            if(operand0_key == bigint_key && operand1_key == float_key)
                return Handlers::BigIntFloat::resolution();
            if(is_smi_or_bool_shape_key(operand0_key) &&
               operand1_key == float_key)
            {
                return IntlikeFloat::resolution();
            }
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }

    public:
        static TrustedResolution resolve(VirtualMachine *vm,
                                         ShapeKey operand0_key,
                                         ShapeKey operand1_key,
                                         TrustedHandlerOperandOrder order,
                                         TrustedHandlerArity requested_arity)
        {
            if(requested_arity != TrustedHandlerArity::Binary)
            {
                return TrustedResolution::no_trusted_handler_call_untrusted();
            }
            if(order == TrustedHandlerOperandOrder::Reflected)
            {
                return resolve_handlers<ReflectedHandlers>(vm, operand0_key,
                                                           operand1_key);
            }
            return resolve_handlers<NormalHandlers>(vm, operand0_key,
                                                    operand1_key);
        }
    };

    template <bool NotEqual, FloatBinaryAdaptation Adaptation>
    static Value trusted_float_equality(ThreadState *thread, Value left,
                                        Value right)
    {
        (void)thread;
        bool equal;
        if constexpr(Adaptation == FloatBinaryAdaptation::FloatFloat)
        {
            equal = left.get_ptr<Float>()->value() ==
                    right.get_ptr<Float>()->value();
        }
        else if constexpr(Adaptation == FloatBinaryAdaptation::FloatIntlike)
        {
            equal = float_equals_intlike(left.get_ptr<Float>()->value(), right);
        }
        else
        {
            equal = float_equals_intlike(right.get_ptr<Float>()->value(), left);
        }
        return equal != NotEqual ? Value::True() : Value::False();
    }

    template <bool NotEqual, FixedWideString ReceiverError>
    struct FloatEqualityOperation
    {
        [[nodiscard]] static Value native(ThreadState *thread, Value self,
                                          Value other)
        {
            if(!has_native_layout<Float>(self))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", ReceiverError.c_str());
            }
            double number = self.get_ptr<Float>()->value();
            bool equal;
            if(has_native_layout<Float>(other))
            {
                equal = number == other.get_ptr<Float>()->value();
            }
            else if(is_intlike_value(other))
            {
                // Use the actual payload for int subclasses too. Unlike
                // CPython 3.14.5's large-int path, this never re-enters their
                // comparison methods based on the numeric magnitude.
                equal = float_equals_intlike(number, other);
            }
            else
            {
                return Value::NotImplemented();
            }
            return equal != NotEqual ? Value::True() : Value::False();
        }

        template <TrustedHandlerEffects Effects,
                  TrustedHandlerSemantics Semantics>
        struct Handlers
        {
            using FloatFloat = TrustedHandlerDefinition<
                trusted_float_equality<NotEqual,
                                       FloatBinaryAdaptation::FloatFloat>,
                Effects, Semantics>;
            using FloatIntlike = TrustedHandlerDefinition<
                trusted_float_equality<NotEqual,
                                       FloatBinaryAdaptation::FloatIntlike>,
                Effects, Semantics>;
            using IntlikeFloat = TrustedHandlerDefinition<
                trusted_float_equality<NotEqual,
                                       FloatBinaryAdaptation::IntlikeFloat>,
                Effects, Semantics>;
            using FloatBigInt = FloatIntlike;
            using BigIntFloat = IntlikeFloat;
        };
    };

    using FloatEqOperation =
        FloatEqualityOperation<false, L"float.__eq__ expects a float receiver">;
    using FloatEqHandlers =
        FloatEqOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::Equal>;
    using FloatEqResolver =
        FloatBinaryResolver<FloatEqHandlers, FloatEqHandlers>;

    using FloatNeOperation =
        FloatEqualityOperation<true, L"float.__ne__ expects a float receiver">;
    using FloatNeHandlers =
        FloatNeOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::NotEqual>;
    using FloatNeResolver =
        FloatBinaryResolver<FloatNeHandlers, FloatNeHandlers>;

    using FloatAddOperation =
        FloatBinaryOperation<float_add,
                             L"float.__add__ expects a float receiver">;
    using FloatRAddOperation =
        FloatBinaryOperation<float_add,
                             L"float.__radd__ expects a float receiver">;
    using FloatAddHandlers =
        FloatAddOperation::Handlers<TrustedHandlerEffects::Allocate,
                                    TrustedHandlerSemantics::Add>;
    using FloatRAddHandlers =
        FloatRAddOperation::Handlers<TrustedHandlerEffects::Allocate,
                                     TrustedHandlerSemantics::Add>;
    using FloatAddResolver =
        FloatBinaryResolver<FloatAddHandlers, FloatAddHandlers>;
    using FloatRAddResolver =
        FloatBinaryResolver<FloatRAddHandlers, FloatAddHandlers>;

    using FloatSubOperation =
        FloatBinaryOperation<float_subtract,
                             L"float.__sub__ expects a float receiver">;
    using FloatRSubOperation =
        FloatBinaryOperation<float_reverse_subtract,
                             L"float.__rsub__ expects a float receiver">;
    using FloatSubHandlers =
        FloatSubOperation::Handlers<TrustedHandlerEffects::Allocate,
                                    TrustedHandlerSemantics::Sub>;
    using FloatRSubHandlers =
        FloatRSubOperation::Handlers<TrustedHandlerEffects::Allocate,
                                     TrustedHandlerSemantics::RSub>;
    using FloatSubResolver =
        FloatBinaryResolver<FloatSubHandlers, FloatRSubHandlers>;
    using FloatRSubResolver =
        FloatBinaryResolver<FloatRSubHandlers, FloatSubHandlers>;

    using FloatMulOperation =
        FloatBinaryOperation<float_multiply,
                             L"float.__mul__ expects a float receiver">;
    using FloatRMulOperation =
        FloatBinaryOperation<float_multiply,
                             L"float.__rmul__ expects a float receiver">;
    using FloatMulHandlers =
        FloatMulOperation::Handlers<TrustedHandlerEffects::Allocate,
                                    TrustedHandlerSemantics::Mul>;
    using FloatRMulHandlers =
        FloatRMulOperation::Handlers<TrustedHandlerEffects::Allocate,
                                     TrustedHandlerSemantics::Mul>;
    using FloatMulResolver =
        FloatBinaryResolver<FloatMulHandlers, FloatMulHandlers>;
    using FloatRMulResolver =
        FloatBinaryResolver<FloatRMulHandlers, FloatMulHandlers>;

    static constexpr TrustedHandlerEffects FloatRaisingBinaryEffects =
        TrustedHandlerEffects::Allocate | TrustedHandlerEffects::MayRaise;

    using FloatPowOperation =
        FloatBinaryOperation<float_power,
                             L"float.__pow__ expects a float receiver">;
    using FloatRPowOperation =
        FloatBinaryOperation<float_reverse_power,
                             L"float.__rpow__ expects a float receiver">;
    using FloatPowHandlers =
        FloatPowOperation::Handlers<FloatRaisingBinaryEffects,
                                    TrustedHandlerSemantics::Generic>;
    using FloatRPowHandlers =
        FloatRPowOperation::Handlers<FloatRaisingBinaryEffects,
                                     TrustedHandlerSemantics::Generic>;
    using FloatPowResolver =
        FloatBinaryResolver<FloatPowHandlers, FloatRPowHandlers>;
    using FloatRPowResolver =
        FloatBinaryResolver<FloatRPowHandlers, FloatPowHandlers>;

    template <typename Operation>
    [[nodiscard]] static Value native_float_pow(ThreadState *thread, Value self,
                                                Value other, Value modulo)
    {
        if(modulo == Value::None())
            return Operation::native(thread, self, other);
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operation::receiver_error.c_str());
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"pow() 3rd argument not allowed unless all "
                          L"arguments are integers");
    }

    using FloatTrueDivOperation =
        FloatBinaryOperation<float_true_divide,
                             L"float.__truediv__ expects a float receiver">;
    using FloatRTrueDivOperation =
        FloatBinaryOperation<float_reverse_true_divide,
                             L"float.__rtruediv__ expects a float receiver">;
    using FloatTrueDivHandlers =
        FloatTrueDivOperation::Handlers<FloatRaisingBinaryEffects,
                                        TrustedHandlerSemantics::TrueDiv>;
    using FloatRTrueDivHandlers =
        FloatRTrueDivOperation::Handlers<FloatRaisingBinaryEffects,
                                         TrustedHandlerSemantics::RTrueDiv>;
    using FloatTrueDivResolver =
        FloatBinaryResolver<FloatTrueDivHandlers, FloatRTrueDivHandlers>;
    using FloatRTrueDivResolver =
        FloatBinaryResolver<FloatRTrueDivHandlers, FloatTrueDivHandlers>;

    using FloatFloorDivOperation =
        FloatBinaryOperation<float_floor_divide,
                             L"float.__floordiv__ expects a float receiver">;
    using FloatRFloorDivOperation =
        FloatBinaryOperation<float_reverse_floor_divide,
                             L"float.__rfloordiv__ expects a float receiver">;
    using FloatFloorDivHandlers =
        FloatFloorDivOperation::Handlers<FloatRaisingBinaryEffects,
                                         TrustedHandlerSemantics::FloorDiv>;
    using FloatRFloorDivHandlers =
        FloatRFloorDivOperation::Handlers<FloatRaisingBinaryEffects,
                                          TrustedHandlerSemantics::RFloorDiv>;
    using FloatFloorDivResolver =
        FloatBinaryResolver<FloatFloorDivHandlers, FloatRFloorDivHandlers>;
    using FloatRFloorDivResolver =
        FloatBinaryResolver<FloatRFloorDivHandlers, FloatFloorDivHandlers>;

    using FloatModOperation =
        FloatBinaryOperation<float_modulo,
                             L"float.__mod__ expects a float receiver">;
    using FloatRModOperation =
        FloatBinaryOperation<float_reverse_modulo,
                             L"float.__rmod__ expects a float receiver">;
    using FloatModHandlers =
        FloatModOperation::Handlers<FloatRaisingBinaryEffects,
                                    TrustedHandlerSemantics::Mod>;
    using FloatRModHandlers =
        FloatRModOperation::Handlers<FloatRaisingBinaryEffects,
                                     TrustedHandlerSemantics::RMod>;
    using FloatModResolver =
        FloatBinaryResolver<FloatModHandlers, FloatRModHandlers>;
    using FloatRModResolver =
        FloatBinaryResolver<FloatRModHandlers, FloatModHandlers>;

    template <OrderingOp Operation>
    static Value float_order_result(std::partial_ordering comparison)
    {
        bool result;
        if constexpr(Operation == OrderingOp::Less)
            result = comparison < 0;
        else if constexpr(Operation == OrderingOp::LessEqual)
            result = comparison <= 0;
        else if constexpr(Operation == OrderingOp::Greater)
            result = comparison > 0;
        else
            result = comparison >= 0;
        return result ? Value::True() : Value::False();
    }

    template <OrderingOp Operation, FloatBinaryAdaptation Adaptation>
    static Value trusted_float_ordering(ThreadState *thread, Value left,
                                        Value right)
    {
        (void)thread;
        if constexpr(Adaptation == FloatBinaryAdaptation::FloatFloat)
            return float_order_result<Operation>(
                left.get_ptr<Float>()->value() <=>
                right.get_ptr<Float>()->value());
        else if constexpr(Adaptation == FloatBinaryAdaptation::FloatIntlike)
            return float_order_result<Operation>(
                compare_float_intlike(left.get_ptr<Float>()->value(), right));
        else
            return float_order_result<Operation>(
                0 <=>
                compare_float_intlike(right.get_ptr<Float>()->value(), left));
    }

    template <OrderingOp Operation, FixedWideString ReceiverError>
    struct FloatOrderingOperation
    {
        [[nodiscard]] static Value native(ThreadState *thread, Value self,
                                          Value other)
        {
            if(!has_native_layout<Float>(self))
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", ReceiverError.c_str());
            double number = self.get_ptr<Float>()->value();
            if(has_native_layout<Float>(other))
                return float_order_result<Operation>(
                    number <=> other.get_ptr<Float>()->value());
            if(is_intlike_value(other))
            {
                // As for equality, builtin methods compare subclass payloads.
                // Only ordinary operator dispatch invokes user overrides.
                return float_order_result<Operation>(
                    compare_float_intlike(number, other));
            }
            return Value::NotImplemented();
        }

        template <TrustedHandlerEffects Effects,
                  TrustedHandlerSemantics Semantics>
        struct Handlers
        {
            using FloatFloat = TrustedHandlerDefinition<
                trusted_float_ordering<Operation,
                                       FloatBinaryAdaptation::FloatFloat>,
                Effects, Semantics>;
            using FloatIntlike = TrustedHandlerDefinition<
                trusted_float_ordering<Operation,
                                       FloatBinaryAdaptation::FloatIntlike>,
                Effects, Semantics>;
            using IntlikeFloat = TrustedHandlerDefinition<
                trusted_float_ordering<Operation,
                                       FloatBinaryAdaptation::IntlikeFloat>,
                Effects, Semantics>;
            using FloatBigInt = FloatIntlike;
            using BigIntFloat = IntlikeFloat;
        };
    };

    using FloatLtOperation =
        FloatOrderingOperation<OrderingOp::Less,
                               L"float.__lt__ expects a float receiver">;
    using FloatLeOperation =
        FloatOrderingOperation<OrderingOp::LessEqual,
                               L"float.__le__ expects a float receiver">;
    using FloatGtOperation =
        FloatOrderingOperation<OrderingOp::Greater,
                               L"float.__gt__ expects a float receiver">;
    using FloatGeOperation =
        FloatOrderingOperation<OrderingOp::GreaterEqual,
                               L"float.__ge__ expects a float receiver">;
    using FloatLtHandlers =
        FloatLtOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::Less>;
    using FloatLeHandlers =
        FloatLeOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::LessEqual>;
    using FloatGtHandlers =
        FloatGtOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::Greater>;
    using FloatGeHandlers =
        FloatGeOperation::Handlers<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::GreaterEqual>;
    using FloatLtResolver =
        FloatBinaryResolver<FloatLtHandlers, FloatGtHandlers>;
    using FloatLeResolver =
        FloatBinaryResolver<FloatLeHandlers, FloatGeHandlers>;
    using FloatGtResolver =
        FloatBinaryResolver<FloatGtHandlers, FloatLtHandlers>;
    using FloatGeResolver =
        FloatBinaryResolver<FloatGeHandlers, FloatLeHandlers>;

    using FloatAbsOperation =
        FloatUnaryOperation<float_abs,
                            L"float.__abs__ expects a float receiver">;
    using FloatNegOperation =
        FloatUnaryOperation<float_negate,
                            L"float.__neg__ expects a float receiver">;
    struct FloatPosOperation
    {
        static Value native(ThreadState *thread, Value self)
        {
            if(!has_native_layout<Float>(self))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"float.__pos__ expects a float receiver");
            }

            Float *value = self.get_ptr<Float>();
            if(value->get_shape() ==
               thread->get_machine()->float_class()->get_instance_root_shape())
            {
                return self;
            }
            return thread->make_object_value<Float>(value->value()).raw_value();
        }

        static Value trusted(ThreadState *thread, Value value)
        {
            (void)thread;
            return value;
        }

        template <TrustedHandlerEffects Effects,
                  TrustedHandlerSemantics Semantics>
        using Handler = TrustedHandlerDefinition<trusted, Effects, Semantics>;
    };
    static TValue<SMI> float_hash_value(TValue<Float> self)
    {
        // CPython 3.14 uses 314159 as the infinity hash. Its
        // _Py_HashDouble processes the mantissa in 28-bit chunks:
        // https://github.com/python/cpython/blob/3.14/Python/pyhash.c
        constexpr int64_t infinity_hash = 314159;
        // Keep NaNs away from common small-integer and infinity hashes.
        constexpr int64_t nan_hash = 0x02e3779b97f4a7c1;
        static_assert(nan_hash > 0 && nan_hash < clover_hash_modulus);
        constexpr int mantissa_chunk_bits = 28;
        constexpr double mantissa_chunk_scale =
            static_cast<double>(uint64_t{1} << mantissa_chunk_bits);
        static_assert(clover_hash_modulus_bits > mantissa_chunk_bits);

        double value = self.extract()->value();
        if(!std::isfinite(value))
        {
            if(std::isinf(value))
            {
                return TValue<SMI>::from_smi(value > 0 ? infinity_hash
                                                       : -infinity_hash);
            }
            // A canonical NaN hash is independent of payload and object
            // location. Dictionaries distinguish NaN keys by identity before
            // equality, so distinct NaNs remain distinct keys despite
            // collisions.
            return TValue<SMI>::from_smi(nan_hash);
        }

        // Preserve the existing SMI hash policy, including its lower endpoint.
        // The positive limit is exclusive: double(value_smi_max) rounds upward.
        if(value >= static_cast<double>(value_smi_min) &&
           value < -static_cast<double>(value_smi_min) &&
           std::trunc(value) == value)
        {
            int64_t hash = static_cast<int64_t>(value);
            return TValue<SMI>::from_smi(hash == -1 ? -2 : hash);
        }

        // Reduce the exact binary value modulo Clover's integer hash modulus.
        // As in CPython's _Py_HashDouble, powers of two become bit rotations
        // modulo the Mersenne modulus; no large integer needs to be allocated.
        int exponent;
        double mantissa = std::frexp(value, &exponent);
        int sign = mantissa < 0 ? -1 : 1;
        mantissa = std::fabs(mantissa);
        constexpr uint64_t modulus = static_cast<uint64_t>(clover_hash_modulus);
        uint64_t hash = 0;
        while(mantissa != 0)
        {
            hash = ((hash << mantissa_chunk_bits) & modulus) |
                   (hash >> (clover_hash_modulus_bits - mantissa_chunk_bits));
            mantissa *= mantissa_chunk_scale;
            exponent -= mantissa_chunk_bits;
            uint64_t digit = static_cast<uint64_t>(mantissa);
            mantissa -= static_cast<double>(digit);
            hash += digit;
            if(hash >= modulus)
            {
                hash -= modulus;
            }
        }
        int bits = static_cast<int>(clover_hash_modulus_bits);
        int rotation = exponent % bits;
        if(rotation < 0)
        {
            rotation += bits;
        }
        hash = ((hash << rotation) & modulus) | (hash >> (bits - rotation));
        int64_t result = static_cast<int64_t>(hash) * sign;
        return TValue<SMI>::from_smi(result == -1 ? -2 : result);
    }

    static Value native_float_hash(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__hash__ expects a float receiver");
        }
        return float_hash_value(TValue<Float>::from_value_assumed(self))
            .raw_value();
    }

    static Value trusted_float_hash(ThreadState *thread, Value self)
    {
        (void)thread;
        return float_hash_value(TValue<Float>::from_value_assumed(self))
            .raw_value();
    }

    static Value float_bool_value(TValue<Float> self)
    {
        return self.extract()->value() != 0.0 ? Value::True() : Value::False();
    }

    static Value native_float_bool(ThreadState *thread, Value self)
    {
        if(!has_native_layout<Float>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"float.__bool__ expects a float receiver");
        }
        return float_bool_value(TValue<Float>::from_value_assumed(self));
    }

    static Value trusted_float_bool(ThreadState *thread, Value self)
    {
        (void)thread;
        return float_bool_value(TValue<Float>::from_value_assumed(self));
    }

    using FloatBoolHandler =
        TrustedHandlerDefinition<trusted_float_bool,
                                 TrustedHandlerEffects::None>;

    using FloatHashHandler =
        TrustedHandlerDefinition<trusted_float_hash,
                                 TrustedHandlerEffects::None,
                                 TrustedHandlerSemantics::Generic>;

    using FloatAbsHandler =
        FloatAbsOperation::Handler<TrustedHandlerEffects::Allocate,
                                   TrustedHandlerSemantics::Generic>;
    using FloatNegHandler =
        FloatNegOperation::Handler<TrustedHandlerEffects::Allocate,
                                   TrustedHandlerSemantics::Neg>;
    using FloatPosHandler =
        FloatPosOperation::Handler<TrustedHandlerEffects::None,
                                   TrustedHandlerSemantics::Pos>;

    template <typename HandlerDefinition>
    class FloatUnaryResolver final
        : public TrustedHandlerResolverBase<HandlerDefinition>
    {
        using Base = TrustedHandlerResolverBase<HandlerDefinition>;
        using Handler = typename Base::template Handler<0>;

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
            ShapeKey float_key = ShapeKey::from_shape(
                vm->float_class()->get_instance_root_shape());
            if(operand0_key == float_key)
            {
                return Handler::resolution();
            }
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
    };

    using FloatBoolResolver = FloatUnaryResolver<FloatBoolHandler>;
    using FloatHashResolver = FloatUnaryResolver<FloatHashHandler>;
    using FloatAbsResolver = FloatUnaryResolver<FloatAbsHandler>;
    using FloatNegResolver = FloatUnaryResolver<FloatNegHandler>;
    using FloatPosResolver = FloatUnaryResolver<FloatPosHandler>;

    BuiltinClassDefinition make_float_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::Float};
        ClassObject *cls = ClassObject::make_builtin_class<Float>(
            vm, vm->get_or_create_interned_string_value(L"float"), 0, nullptr,
            0, vm->object_class(), SubclassPolicy::Allowed,
            immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    void install_float_class_methods(VirtualMachine *vm)
    {
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> defaults(
            thread, vm->get_default_thread()->make_object_value<Tuple>(1));
        defaults.extract()->initialize_item_unchecked(thread, 0,
                                                      Value::from_smi(0));
        StackRoot<TValue<Tuple>> pow_defaults(
            thread, thread->make_object_value<Tuple>(1));
        pow_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                          Value::None());
        BuiltinIntrinsicMethod methods[] = {
            with_defaults(builtin_intrinsic_method(
                              L"__new__", native_float_new,
                              L"Create a float from a numeric value."),
                          defaults.value()),
            builtin_intrinsic_method(L"__str__", native_float_str,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_float_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__float__", native_float_float,
                                     L"Return self as an exact float."),
            builtin_intrinsic_method(L"__int__", native_float_int,
                                     L"Truncate self toward zero."),
            builtin_intrinsic_method(L"__trunc__", native_float_trunc,
                                     L"Truncate self toward zero."),
            builtin_intrinsic_method(L"__floor__", native_float_floor,
                                     L"Return the greatest integer <= self."),
            builtin_intrinsic_method(L"__ceil__", native_float_ceil,
                                     L"Return the least integer >= self."),
            with_defaults(
                builtin_intrinsic_method(L"__round__", native_float_round,
                                         L"Round self to a given precision."),
                pow_defaults.value()),
            builtin_intrinsic_method(
                L"is_integer", native_float_is_integer,
                L"Return whether self is a finite integer."),
            builtin_intrinsic_method(L"hex", native_float_hex,
                                     L"Return a hexadecimal representation of "
                                     L"a floating-point number."),
            builtin_intrinsic_method(L"as_integer_ratio",
                                     native_float_as_integer_ratio,
                                     L"Return the exact reduced integer ratio "
                                     L"with positive denominator."),
            builtin_intrinsic_method(L"conjugate", native_float_conjugate,
                                     L"Return self as an exact float."),
            with_trusted_handler_resolver<FloatEqResolver>(
                vm,
                builtin_intrinsic_method(L"__eq__", FloatEqOperation::native,
                                         L"Return self == value.")),
            with_trusted_handler_resolver<FloatNeResolver>(
                vm,
                builtin_intrinsic_method(L"__ne__", FloatNeOperation::native,
                                         L"Return self != value.")),
            with_trusted_handler_resolver<FloatAddResolver>(
                vm,
                builtin_intrinsic_method(L"__add__", FloatAddOperation::native,
                                         L"Return self + value.")),
            with_trusted_handler_resolver<FloatRAddResolver>(
                vm, builtin_intrinsic_method(L"__radd__",
                                             FloatRAddOperation::native,
                                             L"Return value + self.")),
            with_trusted_handler_resolver<FloatSubResolver>(
                vm,
                builtin_intrinsic_method(L"__sub__", FloatSubOperation::native,
                                         L"Return self - value.")),
            with_trusted_handler_resolver<FloatRSubResolver>(
                vm, builtin_intrinsic_method(L"__rsub__",
                                             FloatRSubOperation::native,
                                             L"Return value - self.")),
            with_trusted_handler_resolver<FloatMulResolver>(
                vm,
                builtin_intrinsic_method(L"__mul__", FloatMulOperation::native,
                                         L"Return self * value.")),
            with_trusted_handler_resolver<FloatRMulResolver>(
                vm, builtin_intrinsic_method(L"__rmul__",
                                             FloatRMulOperation::native,
                                             L"Return value * self.")),
            with_trusted_handler_resolver<FloatPowResolver>(
                vm, with_defaults(builtin_intrinsic_method(
                                      L"__pow__",
                                      native_float_pow<FloatPowOperation>,
                                      L"Return pow(self, value, mod)."),
                                  pow_defaults.value())),
            with_trusted_handler_resolver<FloatRPowResolver>(
                vm, with_defaults(builtin_intrinsic_method(
                                      L"__rpow__",
                                      native_float_pow<FloatRPowOperation>,
                                      L"Return pow(value, self, mod)."),
                                  pow_defaults.value())),
            with_trusted_handler_resolver<FloatTrueDivResolver>(
                vm, builtin_intrinsic_method(L"__truediv__",
                                             FloatTrueDivOperation::native,
                                             L"Return self / value.")),
            with_trusted_handler_resolver<FloatRTrueDivResolver>(
                vm, builtin_intrinsic_method(L"__rtruediv__",
                                             FloatRTrueDivOperation::native,
                                             L"Return value / self.")),
            with_trusted_handler_resolver<FloatFloorDivResolver>(
                vm, builtin_intrinsic_method(L"__floordiv__",
                                             FloatFloorDivOperation::native,
                                             L"Return self // value.")),
            with_trusted_handler_resolver<FloatRFloorDivResolver>(
                vm, builtin_intrinsic_method(L"__rfloordiv__",
                                             FloatRFloorDivOperation::native,
                                             L"Return value // self.")),
            with_trusted_handler_resolver<FloatModResolver>(
                vm,
                builtin_intrinsic_method(L"__mod__", FloatModOperation::native,
                                         L"Return self % value.")),
            with_trusted_handler_resolver<FloatRModResolver>(
                vm, builtin_intrinsic_method(L"__rmod__",
                                             FloatRModOperation::native,
                                             L"Return value % self.")),
            with_trusted_handler_resolver<FloatLtResolver>(
                vm,
                builtin_intrinsic_method(L"__lt__", FloatLtOperation::native,
                                         L"Return self < value.")),
            with_trusted_handler_resolver<FloatLeResolver>(
                vm,
                builtin_intrinsic_method(L"__le__", FloatLeOperation::native,
                                         L"Return self <= value.")),
            with_trusted_handler_resolver<FloatGtResolver>(
                vm,
                builtin_intrinsic_method(L"__gt__", FloatGtOperation::native,
                                         L"Return self > value.")),
            with_trusted_handler_resolver<FloatGeResolver>(
                vm,
                builtin_intrinsic_method(L"__ge__", FloatGeOperation::native,
                                         L"Return self >= value.")),
            with_trusted_handler_resolver<FloatBoolResolver>(
                vm, builtin_intrinsic_method(L"__bool__", native_float_bool,
                                             L"Return self != 0.")),
            with_trusted_handler_resolver<FloatHashResolver>(
                vm, builtin_intrinsic_method(L"__hash__", native_float_hash,
                                             L"Return hash(self).")),
            with_trusted_handler_resolver<FloatNegResolver>(
                vm,
                builtin_intrinsic_method(L"__neg__", FloatNegOperation::native,
                                         L"Return -self.")),
            with_trusted_handler_resolver<FloatAbsResolver>(
                vm,
                builtin_intrinsic_method(L"__abs__", FloatAbsOperation::native,
                                         L"Return abs(self).")),
            with_trusted_handler_resolver<FloatPosResolver>(
                vm,
                builtin_intrinsic_method(L"__pos__", FloatPosOperation::native,
                                         L"Return +self.")),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->float_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    void install_float_helpers(VirtualMachine *vm, ModuleObject *module)
    {
        auto helper = builtin_intrinsic_method(L"_clover_float_fromhex_impl",
                                               native_float_fromhex);
        auto function = unwrap_bootstrap_expected(
            vm, make_intrinsic_function(vm, helper), "creating float helper");
        unwrap_bootstrap_expected(
            vm,
            module->set_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(helper.name),
                function.raw_value()),
            "installing float helper");
    }

    void install_float_python_methods(VirtualMachine *vm, ModuleObject *module)
    {
        ThreadState *thread = vm->get_default_thread();
        Value function = module->get_own_property(
            vm->get_or_create_interned_string_value(L"_clover_float_fromhex"));
        if(!has_native_layout<Function>(function))
            fatal("missing float.fromhex Python method");
        StackRoot<TValue<ClassMethod>> method(
            thread, thread->make_object_value<ClassMethod>(function));
        constexpr DescriptorFlags flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        if(!vm->float_class()->define_own_property(
               vm->get_default_thread(),
               vm->get_or_create_interned_string_value(L"fromhex"),
               method.raw_value(), flags))
            fatal("failed to install float.fromhex");
    }

}  // namespace cl
