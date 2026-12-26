#include "builtin_types/str_percent_format.h"

#include "builtin_types/dict.h"
#include "builtin_types/float.h"
#include "builtin_types/int.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/value_string.h"
#include "runtime/exception_propagation.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <fmt/xchar.h>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace cl
{
    namespace
    {
        struct FormatSpec
        {
            wchar_t conversion = 0;
            size_t width = 0;
            int precision = -1;
            bool left = false;
            bool plus = false;
            bool blank = false;
            bool alternate = false;
            bool zero = false;

            bool is_text() const
            {
                return conversion == L's' || conversion == L'r';
            }
        };

        constexpr size_t result_limit = 1'048'576;

        std::optional<size_t> read_decimal(std::wstring_view format,
                                           size_t &position, size_t limit)
        {
            size_t result = 0;
            while(position < format.size() && format[position] >= L'0' &&
                  format[position] <= L'9')
            {
                size_t digit = size_t(format[position] - L'0');
                if(result > (limit - digit) / 10)
                    return std::nullopt;
                result = 10 * result + digit;
                ++position;
            }
            return result;
        }

        [[nodiscard]] Expected<FormatSpec> read_spec(ThreadState *thread,
                                                     std::wstring_view format,
                                                     size_t &position)
        {
            FormatSpec spec;
            while(position < format.size())
            {
                switch(format[position])
                {
                    case L'-':
                        spec.left = true;
                        break;
                    case L'+':
                        spec.plus = true;
                        break;
                    case L' ':
                        spec.blank = true;
                        break;
                    case L'#':
                        spec.alternate = true;
                        break;
                    case L'0':
                        spec.zero = true;
                        break;
                    default:
                        goto end_flags;
                }
                ++position;
            }
        end_flags:
            const auto width =
                read_decimal(format, position,
                             size_t(std::numeric_limits<ptrdiff_t>::max()));
            if(!width)
                return Expected<FormatSpec>::raise_exception(
                    thread, L"ValueError", L"width too big");
            spec.width = *width;
            if(position < format.size() && format[position] == L'.')
            {
                ++position;
                const auto precision = read_decimal(
                    format, position, size_t(std::numeric_limits<int>::max()));
                if(!precision)
                    return Expected<FormatSpec>::raise_exception(
                        thread, L"ValueError", L"precision too big");
                spec.precision = static_cast<int>(*precision);
            }
            if(position == format.size())
                return Expected<FormatSpec>::raise_exception(
                    thread, L"ValueError", L"incomplete format");
            spec.conversion = format[position++];
            if(spec.conversion == L'*')
                return Expected<FormatSpec>::raise_exception(
                    thread, L"ValueError",
                    L"dynamic format width and precision are unsupported");
            return Expected<FormatSpec>::ok(spec);
        }

        class PercentFormatter
        {
        public:
            PercentFormatter(ThreadState *thread, TValue<String> format,
                             Value arguments)
                : thread(thread), format(thread, format),
                  arguments(thread, arguments),
                  tuple_arguments(has_native_layout<Tuple>(arguments)),
                  mapping_arguments(has_native_layout<Dict>(arguments))
            {
            }

            [[nodiscard]] Value run();

        private:
            [[nodiscard]] Value format_field();
            [[nodiscard]] Value lookup_key();
            [[nodiscard]] Value next_argument();
            [[nodiscard]] Value format_text(const FormatSpec &spec,
                                            Value value);
            [[nodiscard]] Value format_decimal(const FormatSpec &spec,
                                               Value value);
            [[nodiscard]] Value format_fixed(const FormatSpec &spec,
                                             Value value);
            [[nodiscard]] Expected<double> real_value(Value value);
            [[nodiscard]] Value write_integer(const FormatSpec &spec,
                                              Value value);
            [[nodiscard]] Value write_text(const FormatSpec &spec,
                                           std::wstring_view text);
            [[nodiscard]] Value write_number(const FormatSpec &spec,
                                             std::wstring_view digits,
                                             bool negative, size_t min_digits,
                                             size_t trailing_zeroes = 0);
            [[nodiscard]] Value write_field(const FormatSpec &spec,
                                            std::wstring_view text,
                                            wchar_t sign, size_t min_digits,
                                            size_t trailing_zeroes = 0);
            [[nodiscard]] Value output_overflow();
            [[nodiscard]] Value unused_arguments();
            bool fits(size_t count) const
            {
                return count <= result_limit - output.size();
            }

            ThreadState *thread;
            StackRoot<TValue<String>> format;
            StackRoot<> arguments;
            std::wstring output;
            size_t position = 0;
            size_t tuple_index = 0;
            bool scalar_consumed = false;
            const bool tuple_arguments;
            const bool mapping_arguments;
        };

        Value PercentFormatter::output_overflow()
        {
            return thread->set_pending_builtin_exception_string(
                L"OverflowError",
                L"formatted string exceeds the 1,048,576-character limit");
        }

        Value PercentFormatter::unused_arguments()
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"not all arguments converted during string formatting");
        }

        Value PercentFormatter::run()
        {
            const size_t length = string_view(format.value()).size();
            while(position < length)
            {
                {
                    std::wstring_view remaining =
                        string_view(format.value()).substr(position);
                    std::wstring_view literal =
                        remaining.substr(0, remaining.find(L'%'));
                    if(!fits(literal.size()))
                        return output_overflow();
                    output.append(literal);
                    position += literal.size();
                }
                if(position < length)
                {
                    ++position;
                    CL_PROPAGATE_EXCEPTION(format_field());
                }
            }
            if(tuple_arguments)
            {
                if(tuple_index != arguments.value().get_ptr<Tuple>()->size())
                    return unused_arguments();
            }
            else if(!mapping_arguments && !scalar_consumed)
            {
                return unused_arguments();
            }
            return thread->make_object_value<String>(output).raw_value();
        }

        Value PercentFormatter::next_argument()
        {
            if(tuple_arguments)
            {
                Tuple *tuple = arguments.value().get_ptr<Tuple>();
                if(tuple_index < tuple->size())
                    return tuple->item_unchecked(tuple_index++);
            }
            else if(!scalar_consumed)
            {
                scalar_consumed = true;
                return arguments.value();
            }
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"not enough arguments for format string");
        }

        Value PercentFormatter::lookup_key()
        {
            if(!mapping_arguments)
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"format requires a mapping");

            std::wstring key;
            {
                std::wstring_view input = string_view(format.value());
                size_t start = ++position;
                size_t depth = 1;
                while(position < input.size() && depth != 0)
                {
                    wchar_t ch = input[position++];
                    if(ch == L'(')
                        ++depth;
                    else if(ch == L')')
                        --depth;
                }
                if(depth != 0)
                    return thread->set_pending_builtin_exception_string(
                        L"ValueError", L"incomplete format key");
                key.assign(input.substr(start, position - start - 1));
            }
            scalar_consumed = true;
            StackRoot<TValue<String>> method(
                thread,
                thread->get_machine()->get_or_create_interned_string_value(
                    L"__getitem__"));
            StackRoot<TValue<String>> key_value(
                thread, thread->make_object_value<String>(key));
            return call_special_method(*thread, arguments.value(),
                                       method.value(),
                                       key_value.value().raw_value());
        }

        Value PercentFormatter::format_field()
        {
            const size_t length = string_view(format.value()).size();
            if(position == length)
                return thread->set_pending_builtin_exception_string(
                    L"ValueError", L"incomplete format");
            wchar_t first = string_view(format.value())[position];
            if(first == L'%')
            {
                if(!fits(1))
                    return output_overflow();
                output += L'%';
                ++position;
                return Value::None();
            }

            StackRoot<> argument(thread, Value::None());
            if(first == L'(')
            {
                Value value = lookup_key();
                CL_PROPAGATE_EXCEPTION(value);
                argument = value;
            }
            FormatSpec spec = CL_TRY(
                read_spec(thread, string_view(format.value()), position));
            if(first != L'(')
            {
                Value value = next_argument();
                CL_PROPAGATE_EXCEPTION(value);
                argument = value;
            }

            switch(spec.conversion)
            {
                case L's':
                case L'r':
                    return format_text(spec, argument.value());
                case L'd':
                case L'i':
                    return format_decimal(spec, argument.value());
                case L'f':
                    return format_fixed(spec, argument.value());
                default:
                    {
                        wchar_t ch = spec.conversion;
                        std::wstring message =
                            fmt::format(L"unsupported format character '{}' "
                                        L"(0x{:x}) at index {}",
                                        ch >= 32 && ch <= 126 ? ch : L'?',
                                        uint32_t(ch), position - 1);
                        return thread->set_pending_builtin_exception_string(
                            L"ValueError", message.c_str());
                    }
            }
        }

        Value PercentFormatter::format_text(const FormatSpec &spec, Value value)
        {
            if(value.is_bool())
                return write_text(spec,
                                  value == Value::True() ? L"True" : L"False");
            if(value.is_smi())
                return write_integer(spec, value);
            if(is_exact_string(thread, value))
            {
                TValue<String> string =
                    TValue<String>::from_value_assumed(value);
                if(spec.conversion == L'r')
                    string = string_repr(thread, string);
                return write_text(spec, string_view(string));
            }
            VirtualMachine *vm = thread->get_machine();
            if(value.is_ptr())
            {
                Shape *shape = value.get_ptr<Object>()->get_shape();
                if(shape == vm->int_class()->get_instance_root_shape())
                    return write_integer(spec, value);
                if(shape == vm->float_class()->get_instance_root_shape())
                    return write_text(
                        spec,
                        format_float_value(value.get_ptr<Float>()->value()));
            }

            Value converted = spec.conversion == L's'
                                  ? value_to_str_string(thread, value)
                                  : value_to_repr_string(thread, value);
            CL_PROPAGATE_EXCEPTION(converted);
            return write_text(
                spec,
                string_view(TValue<String>::from_value_assumed(converted)));
        }

        Value PercentFormatter::format_decimal(const FormatSpec &spec,
                                               Value value)
        {
            if(is_intlike_value(value))
                return write_integer(spec, value);
            if(!has_native_layout<Float>(value))
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"decimal format requires a real number");

            Float *number = value.get_ptr<Float>();
            if(number->get_shape() ==
               thread->get_machine()->float_class()->get_instance_root_shape())
            {
                Value integer =
                    CL_TRY(int_value_from_double(thread, number->value()));
                return write_integer(spec, integer);
            }

            StackRoot<> receiver(thread, value);
            TValue<String> method =
                thread->get_machine()->get_or_create_interned_string_value(
                    L"__int__");
            Value integer =
                call_special_method(*thread, receiver.value(), method);
            CL_PROPAGATE_EXCEPTION(integer);
            if(!is_intlike_value(integer))
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"__int__ returned a non-integer");
            return write_integer(spec, integer);
        }

        Expected<double> PercentFormatter::real_value(Value value)
        {
            if(value.is_smi())
                return Expected<double>::ok(
                    static_cast<double>(value.get_smi()));
            if(value.is_bool())
                return Expected<double>::ok(value == Value::True() ? 1.0 : 0.0);
            if(has_native_layout<Float>(value))
                return Expected<double>::ok(value.get_ptr<Float>()->value());
            if(!has_native_layout<BigInt>(value))
                return Expected<double>::raise_exception(
                    thread, L"TypeError",
                    L"float format requires a real number");

            VirtualMachine *vm = thread->get_machine();
            if(value.get_ptr<BigInt>()->get_shape() ==
               vm->int_class()->get_instance_root_shape())
                return bigint_to_double(thread,
                                        value.get_ptr<BigInt>()->view());

            StackRoot<> receiver(thread, value);
            TValue<String> method =
                vm->get_or_create_interned_string_value(L"__float__");
            if(resolve_special_method_read_descriptor(thread, receiver.value(),
                                                      method)
                   .is_found())
            {
                Value converted =
                    call_special_method(*thread, receiver.value(), method);
                if(converted.is_exception_marker())
                    return Expected<double>::propagate_exception(thread);
                if(!has_native_layout<Float>(converted))
                    return Expected<double>::raise_exception(
                        thread, L"TypeError",
                        L"__float__ returned a non-float");
                return Expected<double>::ok(
                    converted.get_ptr<Float>()->value());
            }
            return bigint_to_double(thread,
                                    receiver.value().get_ptr<BigInt>()->view());
        }

        Value PercentFormatter::format_fixed(const FormatSpec &spec,
                                             Value value)
        {
            double number = CL_TRY(real_value(value));
            if(std::isnan(number))
                return write_number(spec, L"nan", false, 0);
            bool negative = std::signbit(number);
            if(std::isinf(number))
                return write_number(spec, L"inf", negative, 0);
            const int precision = spec.precision < 0 ? 6 : spec.precision;
            const size_t minimum_length =
                1 + size_t(precision) +
                size_t(precision != 0 || spec.alternate);
            if(!fits(std::max(spec.width, minimum_length)))
                return output_overflow();

            // Even the smallest binary64 subnormal terminates after 1074
            // fractional decimal places. Append any remaining zeroes only
            // after checking the exact field size, including sign and padding.
            constexpr int exact_precision =
                std::numeric_limits<double>::digits -
                std::numeric_limits<double>::min_exponent;
            const int render_precision = std::min(precision, exact_precision);
            const double magnitude = std::fabs(number);
            const std::wstring digits =
                spec.alternate
                    ? fmt::format(L"{:#.{}f}", magnitude, render_precision)
                    : fmt::format(L"{:.{}f}", magnitude, render_precision);
            const size_t decimal_point = digits.find(L'.');
            const size_t rendered_fractional_digits =
                decimal_point == std::wstring::npos
                    ? 0
                    : digits.size() - decimal_point - 1;
            return write_number(spec, digits, negative, 0,
                                size_t(precision) - rendered_fractional_digits);
        }

        Value PercentFormatter::write_integer(const FormatSpec &spec,
                                              Value value)
        {
            std::wstring heap_digits;
            wchar_t small_digits[32];
            std::wstring_view text;
            if(value.is_smi() || value.is_bool())
            {
                int64_t integer = value.is_smi()
                                      ? value.get_smi()
                                      : int64_t(value == Value::True());
                fmt::format_int ascii(integer);
                for(size_t index = 0; index < ascii.size(); ++index)
                    small_digits[index] = wchar_t(ascii.data()[index]);
                text = std::wstring_view(small_digits, ascii.size());
            }
            else
            {
                heap_digits =
                    bigint_to_decimal_string(value.get_ptr<BigInt>()->view());
                text = heap_digits;
            }

            if(spec.is_text())
                return write_text(spec, text);
            bool negative = text.front() == L'-';
            if(negative)
                text.remove_prefix(1);
            return write_number(spec, text, negative,
                                size_t(std::max(spec.precision, 0)));
        }

        Value PercentFormatter::write_text(const FormatSpec &spec,
                                           std::wstring_view text)
        {
            if(spec.precision >= 0)
                text = text.substr(0, size_t(spec.precision));
            return write_field(spec, text, 0, 0);
        }

        Value PercentFormatter::write_number(const FormatSpec &spec,
                                             std::wstring_view digits,
                                             bool negative, size_t min_digits,
                                             size_t trailing_zeroes)
        {
            wchar_t sign = 0;
            if(negative)
                sign = L'-';
            else if(spec.plus)
                sign = L'+';
            else if(spec.blank)
                sign = L' ';
            return write_field(spec, digits, sign, min_digits, trailing_zeroes);
        }

        Value PercentFormatter::write_field(const FormatSpec &spec,
                                            std::wstring_view text,
                                            wchar_t sign, size_t min_digits,
                                            size_t trailing_zeroes)
        {
            if(!fits(text.size()) ||
               trailing_zeroes > result_limit - text.size())
                return output_overflow();
            const size_t text_length = text.size() + trailing_zeroes;
            size_t digit_count = std::max(min_digits, text_length);
            size_t length = digit_count + size_t(sign != 0);
            size_t width = std::max(spec.width, length);
            if(!fits(width))
                return output_overflow();
            size_t padding = width - length;
            bool zero_pad = !spec.is_text() && spec.zero && !spec.left;
            if(!spec.left && !zero_pad)
                output.append(padding, L' ');
            if(sign != 0)
                output += sign;
            output.append(digit_count - text_length + (zero_pad ? padding : 0),
                          L'0');
            output.append(text);
            output.append(trailing_zeroes, L'0');
            if(spec.left)
                output.append(padding, L' ');
            return Value::None();
        }
    }  // namespace

    Value format_percent_string(ThreadState *thread, TValue<String> format,
                                Value arguments)
    {
        return PercentFormatter(thread, format, arguments).run();
    }
}  // namespace cl
