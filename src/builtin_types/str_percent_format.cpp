#include "builtin_types/str_percent_format.h"

#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/value_string.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include <algorithm>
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
        };

        constexpr size_t string_limit =
            std::min(size_t(value_smi_max),
                     (std::numeric_limits<size_t>::max() - sizeof(String)) /
                         sizeof(cl_wchar));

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
                    case L' ':
                    case L'#':
                    case L'0':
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
                  tuple_arguments(has_native_layout<Tuple>(arguments))
            {
            }

            [[nodiscard]] Value run();

        private:
            [[nodiscard]] Value format_field();
            [[nodiscard]] Value next_argument();
            [[nodiscard]] Value format_text(const FormatSpec &spec,
                                            Value value);
            [[nodiscard]] Value write_text(const FormatSpec &spec,
                                           std::wstring_view text);
            [[nodiscard]] Value output_overflow();
            [[nodiscard]] Value unused_arguments();
            bool fits(size_t count) const
            {
                return count <= std::min(string_limit, output.max_size()) -
                                    output.size();
            }

            ThreadState *thread;
            StackRoot<TValue<String>> format;
            StackRoot<> arguments;
            std::wstring output;
            size_t position = 0;
            size_t tuple_index = 0;
            bool scalar_consumed = false;
            const bool tuple_arguments;
        };

        Value PercentFormatter::output_overflow()
        {
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"formatted string exceeds storage limit");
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
            else if(!scalar_consumed)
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

            FormatSpec spec = CL_TRY(
                read_spec(thread, string_view(format.value()), position));
            Value value = next_argument();
            CL_PROPAGATE_EXCEPTION(value);
            StackRoot<> argument(thread, value);

            switch(spec.conversion)
            {
                case L's':
                case L'r':
                    return format_text(spec, argument.value());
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
            if(is_exact_string(thread, value))
            {
                TValue<String> string =
                    TValue<String>::from_value_assumed(value);
                if(spec.conversion == L'r')
                    string = string_repr(thread, string);
                return write_text(spec, string_view(string));
            }
            Value converted = spec.conversion == L's'
                                  ? value_to_str_string(thread, value)
                                  : value_to_repr_string(thread, value);
            CL_PROPAGATE_EXCEPTION(converted);
            return write_text(
                spec,
                string_view(TValue<String>::from_value_assumed(converted)));
        }

        Value PercentFormatter::write_text(const FormatSpec &spec,
                                           std::wstring_view text)
        {
            if(spec.precision >= 0)
                text = text.substr(0, size_t(spec.precision));
            size_t width = std::max(spec.width, text.size());
            if(!fits(width))
                return output_overflow();
            size_t padding = width - text.size();
            if(!spec.left)
                output.append(padding, L' ');
            output.append(text);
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
