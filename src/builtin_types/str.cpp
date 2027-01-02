#include "builtin_types/str.h"
#include "builtin_types/hash.h"
#include "builtin_types/int.h"
#include "builtin_types/join.h"
#include "builtin_types/line_tab.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/padding.h"
#include "builtin_types/search_range.h"
#include "builtin_types/separator_search.h"
#include "builtin_types/slice.h"
#include "builtin_types/str_percent_format.h"
#include "builtin_types/string_builder.h"
#include "builtin_types/string_iterator.h"
#include "builtin_types/strip_scan.h"
#include "builtin_types/tail_match.h"
#include "builtin_types/tuple.h"
#include "builtin_types/unicode.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/value_string.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <absl/container/inlined_vector.h>
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <limits>
#include <vector>

namespace cl
{
    bool is_exact_string(ThreadState *thread, Value value)
    {
        return value.is_ptr() && value.get_ptr<Object>()->get_shape() ==
                                     thread->get_exact_string_shape();
    }

    static Value smi_to_str_string(ThreadState *thread, Value value)
    {
        assert(value.is_smi());

        int64_t smi = value.get_smi();
        uint64_t magnitude;
        bool negative = smi < 0;
        if(negative)
        {
            magnitude = static_cast<uint64_t>(-(smi + 1)) + 1;
        }
        else
        {
            magnitude = static_cast<uint64_t>(smi);
        }

        cl_wchar buffer[32];
        size_t pos = std::size(buffer);
        do
        {
            buffer[--pos] = static_cast<cl_wchar>(L'0' + (magnitude % 10));
            magnitude /= 10;
        }
        while(magnitude != 0);
        if(negative)
        {
            buffer[--pos] = L'-';
        }

        size_t len = std::size(buffer) - pos;
        TValue<String> result = thread->make_object_value<String>(
            TValue<SMI>::from_smi(static_cast<int64_t>(len)));
        for(size_t idx = 0; idx < len; ++idx)
        {
            result.extract()->data[idx] = buffer[pos + idx];
        }
        return result.raw_value();
    }

    void String::install_bootstrap_class(ThreadState *thread,
                                         ClassObject *new_cls)
    {
        assert(new_cls != nullptr);
        if(!Object::is_class_bootstrapped())
        {
            Object::install_bootstrap_class(thread, new_cls);
        }
        else
        {
            assert(Object::get_shape()->get_class() == new_cls);
        }
        if(Object::get_shape() == nullptr)
        {
            Object::set_shape(thread, new_cls->get_instance_root_shape());
        }
    }

    [[nodiscard]] NOINLINE static Value
    str_new_subclass_slow(ThreadState *thread, Value cls_value, Value obj)
    {
        if(!has_native_layout<ClassObject>(cls_value))
        {
            TValue<String> name = thread->class_of_value(cls_value)->get_name();
            std::wstring message = L"str.__new__(X): X is not a type object (";
            message.append(name.extract()->data,
                           size_t(name.extract()->count.extract()));
            message += L")";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        TValue<ClassObject> cls =
            TValue<ClassObject>::from_value_assumed(cls_value);
        if(!is_subclass_of(cls.extract(), thread->get_machine()->str_class()))
        {
            TValue<String> name = cls.extract()->get_name();
            std::wstring class_name(name.extract()->data,
                                    size_t(name.extract()->count.extract()));
            std::wstring message = L"str.__new__(" + class_name + L"): " +
                                   class_name + L" is not a subtype of str";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        assert(cls.extract()->instance_native_layout_id() ==
               NativeLayoutId::String);
        assert(cls.extract()->get_instance_inline_slot_capacity() == 0);
        Value converted;
        if(is_exact_string(thread, obj))
        {
            converted = obj;
        }
        else if(obj.is_smi())
        {
            converted = smi_to_str_string(thread, obj);
        }
        else
        {
            StackRoot<TValue<ClassObject>> retained_cls(thread, cls);
            converted = value_to_str_string(thread, obj);
            CL_PROPAGATE_EXCEPTION(converted);
            cls = retained_cls.value();
        }
        StackRoot<TValue<String>> text(
            thread, TValue<String>::from_value_assumed(converted));
        return thread
            ->make_internal_value<String>(cls.extract(),
                                          string_view(text.value()))
            .raw_value();
    }

    [[nodiscard]] static Value native_str_new(ThreadState *thread,
                                              Value cls_value, Value obj)
    {
        if(cls_value != Value::from_oop(thread->get_machine()->str_class()))
        {
            return str_new_subclass_slow(thread, cls_value, obj);
        }
        if(is_exact_string(thread, obj))
        {
            return obj;
        }
        if(obj.is_smi())
        {
            return smi_to_str_string(thread, obj);
        }
        return value_to_str_string(thread, obj);
    }

    TValue<String> exact_string_from_contents(ThreadState *thread,
                                              TValue<String> text)
    {
        if(is_exact_string(thread, text.raw_value()))
        {
            return text;
        }
        StackRoot<TValue<String>> source(thread, text);
        TValue<SMI> count = source.extract()->count.value();
        TValue<String> result = thread->make_object_value<String>(count);
        if(count.extract() != 0)
        {
            std::memcpy(result.extract()->data, source.extract()->data,
                        size_t(count.extract()) * sizeof(cl_wchar));
        }
        return result;
    }

    static Value native_str_str(ThreadState *thread, Value self)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__str__ expects a str receiver");
        }
        return exact_string_from_contents(
                   thread, TValue<String>::from_value_assumed(self))
            .raw_value();
    }

    static Value native_str_repr(ThreadState *thread, Value self)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__repr__ expects a str receiver");
        }

        return string_repr(thread, TValue<String>::from_value_assumed(self))
            .raw_value();
    }

    TValue<String> string_repr(ThreadState *thread, TValue<String> string)
    {
        String *str = string.extract();
        StringBuilder builder;
        builder.append_char(L'\'');
        size_t n_chars = size_t(str->count.extract());
        for(size_t idx = 0; idx < n_chars; ++idx)
        {
            switch(str->data[idx])
            {
                case L'\\':
                    builder.append_c_str(L"\\\\");
                    break;
                case L'\'':
                    builder.append_c_str(L"\\'");
                    break;
                case L'\n':
                    builder.append_c_str(L"\\n");
                    break;
                case L'\r':
                    builder.append_c_str(L"\\r");
                    break;
                case L'\t':
                    builder.append_c_str(L"\\t");
                    break;
                default:
                    builder.append_char(str->data[idx]);
                    break;
            }
        }
        builder.append_char(L'\'');
        return TValue<String>::from_value_assumed(builder.finish(thread));
    }

    [[nodiscard]] static Value native_str_mod(ThreadState *thread, Value self,
                                              Value arguments)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__mod__ expects a str receiver");
        }
        return format_percent_string(
            thread, TValue<String>::from_value_assumed(self), arguments);
    }

    [[nodiscard]] static Value native_str_rmod(ThreadState *thread, Value self,
                                               Value format)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__rmod__ expects a str receiver");
        }
        if(!has_native_layout<String>(format))
        {
            return Value::NotImplemented();
        }
        return format_percent_string(
            thread, TValue<String>::from_value_assumed(format), self);
    }

    static Value native_str_len(ThreadState *thread, Value self)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__len__ expects a str receiver");
        }
        return self.get_ptr<String>()->count.raw_value();
    }

    static Value native_str_hash(ThreadState *thread, Value self)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__hash__ expects a str receiver");
        }
        return string_hash_normalized(TValue<String>::from_value_assumed(self))
            .raw_value();
    }

    static Value native_str_add(ThreadState *thread, Value left_value,
                                Value right_value)
    {
        if(!has_native_layout<String>(left_value))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"str.__add__ expects a str receiver");
        }
        if(!has_native_layout<String>(right_value))
        {
            return Value::NotImplemented();
        }

        return left_value.get_ptr<String>()
            ->concat(thread, right_value.get_ptr<String>())
            .raw_value();
    }

    struct StrEqOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__eq__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_eq(left, right) ? Value::True() : Value::False();
        }
    };

    struct StrNeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__ne__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_eq(left, right) ? Value::False() : Value::True();
        }
    };

    struct StrLtOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__lt__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_compare(left, right) < 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct StrLeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__le__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_compare(left, right) <= 0 ? Value::True()
                                                    : Value::False();
        }
    };

    struct StrGtOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__gt__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_compare(left, right) > 0 ? Value::True()
                                                   : Value::False();
        }
    };

    struct StrGeOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::None;
        static constexpr const wchar_t *receiver_error =
            L"str.__ge__ expects a str receiver";

        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            (void)thread;
            return string_compare(left, right) >= 0 ? Value::True()
                                                    : Value::False();
        }
    };

    struct StrAddOperator
    {
        static constexpr auto effects = TrustedHandlerEffects::Allocate;
        Value operator()(ThreadState *thread, TValue<String> left,
                         TValue<String> right) const
        {
            return left.extract()->concat(thread, right.extract()).raw_value();
        }
    };

    template <typename Operator>
    static Value native_str_compare_operator(ThreadState *thread, Value self,
                                             Value other)
    {
        if(!has_native_layout<String>(self))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", Operator::receiver_error);
        }
        if(!has_native_layout<String>(other))
        {
            return Value::NotImplemented();
        }
        return Operator{}(thread, TValue<String>::from_value_assumed(self),
                          TValue<String>::from_value_assumed(other));
    }

    template <typename Operator>
    static Value trusted_str_str_operator(ThreadState *thread, Value left_value,
                                          Value right_value)
    {
        return Operator{}(thread,
                          TValue<String>::from_value_assumed(left_value),
                          TValue<String>::from_value_assumed(right_value));
    }

    template <typename Operator>
    static TrustedResolution
    resolve_trusted_str_str_handler(VirtualMachine *vm, ShapeKey operand0_key,
                                    ShapeKey operand1_key)
    {
        ShapeKey str_key = ShapeKey::from_shape(vm->str_instance_root_shape());
        if(operand0_key == str_key && operand1_key == str_key)
        {
            return TrustedHandlerDefinition<trusted_str_str_operator<Operator>,
                                            Operator::effects>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    template <typename NormalOperator, typename ReflectedOperator>
    static TrustedResolution resolve_trusted_str_str_resolver(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(order == TrustedHandlerOperandOrder::Reflected)
        {
            return resolve_trusted_str_str_handler<ReflectedOperator>(
                vm, operand0_key, operand1_key);
        }
        return resolve_trusted_str_str_handler<NormalOperator>(vm, operand0_key,
                                                               operand1_key);
    }

    static Value trusted_str_hash(ThreadState *thread, Value value)
    {
        (void)thread;
        return string_hash_normalized(TValue<String>::from_value_assumed(value))
            .raw_value();
    }

    static TrustedResolution resolve_trusted_str_hash_handler(
        VirtualMachine *vm, ShapeKey operand0_key, ShapeKey operand1_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)operand1_key;
        (void)order;

        if(requested_arity != TrustedHandlerArity::Unary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        ShapeKey str_key = ShapeKey::from_shape(vm->str_instance_root_shape());
        if(operand0_key == str_key)
        {
            return TrustedHandlerDefinition<
                trusted_str_hash, TrustedHandlerEffects::None>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static Value require_str_receiver(ThreadState *thread, Value self,
                                      const wchar_t *method_name)
    {
        if(!has_native_layout<String>(self))
        {
            std::wstring message = L"str.";
            message += method_name;
            message += L" expects a str receiver";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        return Value::None();
    }

    static Value require_string_argument(ThreadState *thread, Value value,
                                         const wchar_t *message)
    {
        if(!has_native_layout<String>(value))
        {
            return thread->set_pending_builtin_exception_string(L"TypeError",
                                                                message);
        }
        return Value::None();
    }

    static Value require_smi_index(ThreadState *thread, Value value,
                                   const wchar_t *message, int64_t &out)
    {
        TValue<SMI> index =
            CL_TRY(try_intlike_value_to_smi(thread, value, message));
        out = index.extract();
        return Value::None();
    }

    [[nodiscard]] static Value
    normalize_string_range(ThreadState *thread, Value self, Value start_value,
                           Value end_value, size_t &start, size_t &end)
    {
        return normalize_search_range(thread,
                                      self.get_ptr<String>()->count.extract(),
                                      start_value, end_value, start, end);
    }

    [[nodiscard]] static Value native_str_iter(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"__iter__"));
        return thread
            ->make_object_value<StringIterator>(
                TValue<String>::from_value_assumed(self))
            .raw_value();
    }

    static Value native_str_getitem(ThreadState *thread, Value self,
                                    Value index_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"__getitem__"));
        if(has_native_layout<Slice>(index_value))
        {
            TValue<Slice> slice =
                TValue<Slice>::from_value_assumed(index_value);
            if(slice.extract()->step.raw_value().is_none())
            {
                NormalizedNonstridedSlice normalized =
                    CL_TRY(normalize_nonstrided_slice_for_length(
                        thread, slice,
                        self.get_ptr<String>()->count.extract()));
                return self.get_ptr<String>()
                    ->get_slice(thread, normalized)
                    .raw_value();
            }
            NormalizedGeneralSlice normalized =
                CL_TRY(normalize_general_slice_for_length(
                    thread, slice, self.get_ptr<String>()->count.extract()));
            return self.get_ptr<String>()
                ->get_slice(thread, normalized)
                .raw_value();
        }
        int64_t py_idx = 0;
        CL_PROPAGATE_EXCEPTION(require_smi_index(
            thread, index_value, L"string indices must be integers or slices",
            py_idx));
        return self.get_ptr<String>()->char_at(thread, py_idx);
    }

    static Value trusted_str_getitem_smi_handler(ThreadState *thread,
                                                 Value self, Value index_value)
    {
        return self.get_ptr<String>()->char_at(thread, index_value.get_smi());
    }

    static Value
    trusted_str_getitem_nonstrided_slice_handler(ThreadState *thread,
                                                 Value self, Value index_value)
    {
        TValue<Slice> slice = TValue<Slice>::from_value_assumed(index_value);
        NormalizedNonstridedSlice normalized =
            CL_TRY(normalize_nonstrided_slice_for_length(
                thread, slice,
                static_cast<int64_t>(self.get_ptr<String>()->count.extract())));
        return self.get_ptr<String>()
            ->get_slice(thread, normalized)
            .raw_value();
    }

    static Value trusted_str_getitem_general_slice_handler(ThreadState *thread,
                                                           Value self,
                                                           Value index_value)
    {
        TValue<Slice> slice = TValue<Slice>::from_value_assumed(index_value);
        NormalizedGeneralSlice normalized =
            CL_TRY(normalize_general_slice_for_length(
                thread, slice,
                static_cast<int64_t>(self.get_ptr<String>()->count.extract())));
        return self.get_ptr<String>()
            ->get_slice(thread, normalized)
            .raw_value();
    }

    static Value trusted_str_contains_handler(ThreadState *thread, Value self,
                                              Value needle_value)
    {
        if(!has_native_layout<String>(needle_value))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"'in <string>' requires string as left operand");
        }
        return self.get_ptr<String>()->find(needle_value.get_ptr<String>()) >= 0
                   ? Value::True()
                   : Value::False();
    }

    static TrustedResolution resolve_trusted_str_getitem_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(container_key != ShapeKey::from_shape(vm->str_instance_root_shape()))
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(key_key == ShapeKey::from_value(Value::from_smi(0)))
        {
            return TrustedHandlerDefinition<
                trusted_str_getitem_smi_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        if(key_key == ShapeKey::from_shape(vm->slice_step_none_shape()))
        {
            return TrustedHandlerDefinition<
                trusted_str_getitem_nonstrided_slice_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        if(key_key == ShapeKey::from_shape(vm->slice_general_shape()))
        {
            return TrustedHandlerDefinition<
                trusted_str_getitem_general_slice_handler,
                TrustedHandlerEffects::MayRaise |
                    TrustedHandlerEffects::Allocate>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static TrustedResolution resolve_trusted_str_contains_handler(
        VirtualMachine *vm, ShapeKey container_key, ShapeKey key_key,
        TrustedHandlerOperandOrder order, TrustedHandlerArity requested_arity)
    {
        (void)key_key;
        assert(order == TrustedHandlerOperandOrder::Normal);
        if(requested_arity != TrustedHandlerArity::Binary)
        {
            return TrustedResolution::no_trusted_handler_call_untrusted();
        }
        if(container_key == ShapeKey::from_shape(vm->str_instance_root_shape()))
        {
            return TrustedHandlerDefinition<
                trusted_str_contains_handler,
                TrustedHandlerEffects::MayRaise>::resolution();
        }
        return TrustedResolution::no_trusted_handler_call_untrusted();
    }

    static Value native_str_lower(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"lower"));
        return self.get_ptr<String>()->lower(thread).raw_value();
    }

    static Value native_str_capitalize(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"capitalize"));
        return self.get_ptr<String>()->capitalize(thread).raw_value();
    }

    static Value native_str_swapcase(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"swapcase"));
        return self.get_ptr<String>()->swapcase(thread).raw_value();
    }

    static Value native_str_upper(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"upper"));
        return self.get_ptr<String>()->upper(thread).raw_value();
    }

    template <TailMatch Tail>
    [[nodiscard]] static Value
    native_str_tailmatch(ThreadState *thread, Value self, Value candidate,
                         Value start_value, Value end_value)
    {
        constexpr const wchar_t *method =
            Tail == TailMatch::Prefix ? L"startswith" : L"endswith";
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, method));
        size_t start, end;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return match_tail_candidates<Tail>(
            thread, TValue<String>::from_value_assumed(self), candidate, start,
            end,
            Tail == TailMatch::Prefix
                ? L"startswith first arg must be str or a tuple of str"
                : L"endswith first arg must be str or a tuple of str",
            Tail == TailMatch::Prefix
                ? L"tuple for startswith must only contain str"
                : L"tuple for endswith must only contain str");
    }

    static Value native_str_find(ThreadState *thread, Value self,
                                 Value needle_value, Value start_value,
                                 Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"find"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value, L"must be str, not other"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return Value::from_smi(self.get_ptr<String>()->find(
            needle_value.get_ptr<String>(), start, end));
    }

    static Value native_str_rfind(ThreadState *thread, Value self,
                                  Value needle_value, Value start_value,
                                  Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"rfind"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value, L"must be str, not other"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return Value::from_smi(self.get_ptr<String>()->rfind(
            needle_value.get_ptr<String>(), start, end));
    }

    static Value native_str_contains(ThreadState *thread, Value self,
                                     Value needle_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"__contains__"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value,
            L"'in <string>' requires string as left operand"));
        return self.get_ptr<String>()->find(needle_value.get_ptr<String>()) >= 0
                   ? Value::True()
                   : Value::False();
    }

    static Value native_str_index(ThreadState *thread, Value self,
                                  Value needle_value, Value start_value,
                                  Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"index"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value, L"must be str, not other"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return self.get_ptr<String>()->index(
            thread, needle_value.get_ptr<String>(), start, end);
    }

    static Value native_str_rindex(ThreadState *thread, Value self,
                                   Value needle_value, Value start_value,
                                   Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"rindex"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value, L"must be str, not other"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return self.get_ptr<String>()->rindex(
            thread, needle_value.get_ptr<String>(), start, end);
    }

    static Value native_str_count(ThreadState *thread, Value self,
                                  Value needle_value, Value start_value,
                                  Value end_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"count"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, needle_value, L"must be str, not other"));
        size_t start = 0;
        size_t end = 0;
        CL_PROPAGATE_EXCEPTION(normalize_string_range(thread, self, start_value,
                                                      end_value, start, end));
        return Value::from_smi(self.get_ptr<String>()->count_substring(
            needle_value.get_ptr<String>(), start, end));
    }

    static Value native_str_removeprefix(ThreadState *thread, Value self,
                                         Value prefix_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"removeprefix"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, prefix_value, L"removeprefix first arg must be str"));
        return self.get_ptr<String>()
            ->removeprefix(thread, prefix_value.get_ptr<String>())
            .raw_value();
    }

    static Value native_str_removesuffix(ThreadState *thread, Value self,
                                         Value suffix_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"removesuffix"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, suffix_value, L"removesuffix first arg must be str"));
        return self.get_ptr<String>()
            ->removesuffix(thread, suffix_value.get_ptr<String>())
            .raw_value();
    }

    static Value require_maxsplit(ThreadState *thread, Value value,
                                  int64_t &out)
    {
        return require_smi_index(thread, value, L"maxsplit must be an integer",
                                 out);
    }

    static void append_string_slice(ThreadState *thread, TValue<List> result,
                                    std::wstring_view slice)
    {
        result.extract()->append(
            thread, thread->make_object_value<String>(slice).raw_value());
    }

    static Value split_empty_separator_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(L"ValueError",
                                                            L"empty separator");
    }

    [[nodiscard]] static Value pad_string(ThreadState *thread,
                                          TValue<String> source, int64_t width,
                                          cl_wchar fill, PaddingKind kind)
    {
        int64_t stored_length = source.extract()->count.extract();
        size_t length = static_cast<size_t>(stored_length);
        if(width <= stored_length)
        {
            if(is_exact_string(thread, source.raw_value()))
                return source.raw_value();
            // No padding: the owning wrapper handles the subclass-to-base
            // copy directly, retaining and reacquiring the source across
            // allocation.
            StackRoot<TValue<String>> owner(thread, source);
            TValue<String> result = thread->make_object_value<String>(
                TValue<SMI>::from_smi(stored_length));
            if(length != 0)
                std::memcpy(result.extract()->data, owner.extract()->data,
                            length * sizeof(cl_wchar));
            return result.raw_value();
        }
        const size_t limit =
            std::min(size_t(value_smi_max),
                     (std::numeric_limits<size_t>::max() - sizeof(String)) /
                         sizeof(cl_wchar));
        auto plan = plan_padding(length, width, limit, kind);
        if(!plan)
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"padded string exceeds storage limit");

        // Keep the source alive and reacquire its payload after allocation.
        // No Python callbacks or safepoints occur while payloads are borrowed.
        StackRoot<TValue<String>> owner(thread, source);
        TValue<String> result = thread->make_object_value<String>(
            TValue<SMI>::from_smi(static_cast<int64_t>(plan->size)));
        write_padding(std::span<const cl_wchar>(owner.extract()->data, length),
                      fill, *plan,
                      std::span<cl_wchar>(result.extract()->data, plan->size),
                      kind);
        return result.raw_value();
    }

    [[nodiscard]] static Value justify_string(ThreadState *thread, Value self,
                                              Value width_value,
                                              Value fill_value,
                                              PaddingKind kind,
                                              const wchar_t *method_name)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, method_name));
        int64_t width = CL_TRY(stored_padding_width(thread, width_value));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, fill_value, L"fill character must be str"));
        if(fill_value.get_ptr<String>()->count.extract() != 1)
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"fill character must be exactly one character long");
        }
        cl_wchar fill = fill_value.get_ptr<String>()->data[0];
        return pad_string(thread, TValue<String>::from_value_assumed(self),
                          width, fill, kind);
    }

    [[nodiscard]] static Value native_str_ljust(ThreadState *thread, Value self,
                                                Value width, Value fill)
    {
        return justify_string(thread, self, width, fill, PaddingKind::Left,
                              L"ljust");
    }

    [[nodiscard]] static Value native_str_rjust(ThreadState *thread, Value self,
                                                Value width, Value fill)
    {
        return justify_string(thread, self, width, fill, PaddingKind::Right,
                              L"rjust");
    }

    [[nodiscard]] static Value
    native_str_center(ThreadState *thread, Value self, Value width, Value fill)
    {
        return justify_string(thread, self, width, fill, PaddingKind::Center,
                              L"center");
    }

    [[nodiscard]] static Value native_str_zfill(ThreadState *thread, Value self,
                                                Value width_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"zfill"));
        int64_t width = CL_TRY(stored_padding_width(thread, width_value));
        return pad_string(thread, TValue<String>::from_value_assumed(self),
                          width, L'0', PaddingKind::Zero);
    }

    static constexpr bool is_python_str_whitespace(wchar_t ch)
    {
        // CPython 3.14 str whitespace, including the ASCII separators.
        const auto code_point = static_cast<uint32_t>(ch);
        if(code_point <= 0x7f)
        {
            return (0x09 <= code_point && code_point <= 0x0d) ||
                   (0x1c <= code_point && code_point <= 0x20);
        }
        return code_point == 0x0085 || code_point == 0x00a0 ||
               code_point == 0x1680 ||
               (0x2000 <= code_point && code_point <= 0x200a) ||
               code_point == 0x2028 || code_point == 0x2029 ||
               code_point == 0x202f || code_point == 0x205f ||
               code_point == 0x3000;
    }

    static Value split_whitespace(ThreadState *thread, Value self,
                                  int64_t maxsplit, bool reverse)
    {
        std::wstring_view view(self.get_ptr<String>()->data,
                               size_t(self.get_ptr<String>()->count.extract()));
        StackRoot<TValue<List>> result(thread,
                                       thread->make_object_value<List>());
        std::vector<std::wstring_view> pieces;
        if(!reverse)
        {
            size_t pos = 0;
            int64_t splits = 0;
            while(pos < view.size())
            {
                while(pos < view.size() && is_python_str_whitespace(view[pos]))
                {
                    ++pos;
                }
                if(pos == view.size())
                {
                    break;
                }
                if(maxsplit >= 0 && splits == maxsplit)
                {
                    append_string_slice(thread, result.value(),
                                        view.substr(pos));
                    return result.value().raw_value();
                }
                size_t start = pos;
                while(pos < view.size() && !is_python_str_whitespace(view[pos]))
                {
                    ++pos;
                }
                append_string_slice(thread, result.value(),
                                    view.substr(start, pos - start));
                ++splits;
            }
            return result.value().raw_value();
        }

        size_t end = view.size();
        int64_t splits = 0;
        while(end > 0)
        {
            while(end > 0 && is_python_str_whitespace(view[end - 1]))
            {
                --end;
            }
            if(end == 0)
            {
                break;
            }
            if(maxsplit >= 0 && splits == maxsplit)
            {
                pieces.push_back(view.substr(0, end));
                break;
            }
            size_t start = end;
            while(start > 0 && !is_python_str_whitespace(view[start - 1]))
            {
                --start;
            }
            pieces.push_back(view.substr(start, end - start));
            end = start;
            ++splits;
        }
        for(auto it = pieces.rbegin(); it != pieces.rend(); ++it)
        {
            append_string_slice(thread, result.value(), *it);
        }
        return result.value().raw_value();
    }

    struct StrSplitPiece
    {
        size_t start;
        size_t size;
    };

    static TValue<String> copy_str_split_piece(ThreadState *thread,
                                               TValue<String> source,
                                               StrSplitPiece piece)
    {
        // Callers root source throughout result construction.
        auto result = thread->make_object_value<String>(
            TValue<SMI>::from_smi(static_cast<int64_t>(piece.size)));
        // Acquire payload pointers after allocation. Only offsets survive
        // the scan; no managed operation occurs during this copy.
        if(piece.size != 0)
            std::copy_n(source.extract()->data + piece.start, piece.size,
                        result.extract()->data);
        return result;
    }

    [[nodiscard]] static Value native_str_splitlines(ThreadState *thread,
                                                     Value self, Value keepends)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"splitlines"));
        assert(keepends.is_bool());
        StackRoot<TValue<String>> source(
            thread, TValue<String>::from_value_assumed(self));
        StackRoot<TValue<List>> result(thread,
                                       thread->make_object_value<List>());
        size_t start = 0;
        while(auto piece = next_line<LineBoundaryKind::Unicode>(
                  std::span<const wchar_t>(
                      source.extract()->data,
                      size_t(source.extract()->count.extract())),
                  start,
                  keepends == Value::True() ? KeepLineEnds::Keep
                                            : KeepLineEnds::Discard))
        {
            if(piece->start == 0 &&
               piece->size == size_t(source.extract()->count.extract()) &&
               is_exact_string(thread, self))
                result.extract()->append(thread, self);
            else
            {
                StackRoot<TValue<String>> part(
                    thread, copy_str_split_piece(thread, source.value(),
                                                 {piece->start, piece->size}));
                result.extract()->append(thread, part.raw_value());
            }
            start = piece->next;
        }
        return result.raw_value();
    }

    [[nodiscard]] static Value
    native_str_expandtabs(ThreadState *thread, Value self, Value tabsize_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"expandtabs"));
        int32_t tabsize = CL_TRY(stored_tabsize(thread, tabsize_value));
        StackRoot<TValue<String>> source(
            thread, TValue<String>::from_value_assumed(self));
        const size_t limit =
            std::min(size_t(value_smi_max),
                     (std::numeric_limits<size_t>::max() - sizeof(String)) /
                         sizeof(wchar_t));
        auto plan = expand_tabs<TabPass::Measure>(
            std::span<const wchar_t>(source.extract()->data,
                                     size_t(source.extract()->count.extract())),
            tabsize, limit);
        if(!plan)
            return thread->set_pending_builtin_exception_string(
                L"OverflowError", L"expanded result exceeds storage limit");
        if(!plan->has_tabs && is_exact_string(thread, self))
            return self;
        TValue<String> result = thread->make_object_value<String>(
            TValue<SMI>::from_smi(static_cast<int64_t>(plan->size)));
        // Allocation is complete. Reacquire both payloads before the native
        // fill.
        auto written = expand_tabs<TabPass::Write>(
            std::span<const wchar_t>(source.extract()->data,
                                     size_t(source.extract()->count.extract())),
            tabsize, limit,
            std::span<wchar_t>(result.extract()->data, plan->size));
        assert(written && written->size == plan->size);
        (void)written;
        return result.raw_value();
    }

    static Value split_explicit(ThreadState *thread, Value self,
                                Value sep_value, int64_t maxsplit,
                                SearchDirection direction)
    {
        StackRoot<TValue<String>> source(
            thread, TValue<String>::from_value_assumed(self));
        StackRoot<TValue<String>> separator(
            thread, TValue<String>::from_value_assumed(sep_value));
        absl::InlinedVector<StrSplitPiece, 8> pieces;
        {
            auto view = string_view(source.value());
            auto sep = string_view(separator.value());
            if(sep.empty())
                return split_empty_separator_error(thread);
            size_t start = 0;
            size_t end = view.size();
            if(maxsplit != 0 && sep.size() <= view.size())
            {
                SeparatorSearch<wchar_t> search(sep, direction);
                while(maxsplit != 0)
                {
                    size_t found = search.find(view, start, end);
                    if(found == std::wstring_view::npos)
                        break;
                    if(direction == SearchDirection::Forward)
                    {
                        pieces.push_back({start, found - start});
                        start = found + sep.size();
                    }
                    else
                    {
                        pieces.push_back(
                            {found + sep.size(), end - found - sep.size()});
                        end = found;
                    }
                    if(maxsplit > 0)
                        --maxsplit;
                }
            }
            pieces.push_back({start, end - start});
        }
        if(direction == SearchDirection::Reverse)
            std::reverse(pieces.begin(), pieces.end());
        StackRoot<TValue<List>> result(thread,
                                       thread->make_object_value<List>());
        for(auto piece: pieces)
        {
            StackRoot<TValue<String>> part(
                thread, copy_str_split_piece(thread, source.value(), piece));
            result.extract()->append(thread, part.raw_value());
        }
        return result.raw_value();
    }

    static Value native_str_split(ThreadState *thread, Value self,
                                  Value sep_value, Value maxsplit_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"split"));
        int64_t maxsplit = -1;
        CL_PROPAGATE_EXCEPTION(
            require_maxsplit(thread, maxsplit_value, maxsplit));
        if(sep_value.is_none())
        {
            return split_whitespace(thread, self, maxsplit, false);
        }
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, sep_value, L"split arg must be str"));
        return split_explicit(thread, self, sep_value, maxsplit,
                              SearchDirection::Forward);
    }

    static Value native_str_rsplit(ThreadState *thread, Value self,
                                   Value sep_value, Value maxsplit_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"rsplit"));
        int64_t maxsplit = -1;
        CL_PROPAGATE_EXCEPTION(
            require_maxsplit(thread, maxsplit_value, maxsplit));
        if(sep_value.is_none())
        {
            return split_whitespace(thread, self, maxsplit, true);
        }
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, sep_value, L"rsplit arg must be str"));
        return split_explicit(thread, self, sep_value, maxsplit,
                              SearchDirection::Reverse);
    }

    static Value partition_string(ThreadState *thread, Value self,
                                  Value sep_value, SearchDirection direction)
    {
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, sep_value, L"separator must be str"));
        StackRoot<TValue<String>> source(
            thread, TValue<String>::from_value_assumed(self));
        StackRoot<TValue<String>> separator(
            thread, TValue<String>::from_value_assumed(sep_value));
        size_t found;
        size_t source_size;
        size_t sep_size;
        {
            auto view = string_view(source.value());
            auto sep = string_view(separator.value());
            if(sep.empty())
                return split_empty_separator_error(thread);
            source_size = view.size();
            sep_size = sep.size();
            found = sep_size > source_size
                        ? std::wstring_view::npos
                        : SeparatorSearch<wchar_t>(sep, direction)
                              .find(view, 0, source_size);
        }
        StackRoot<TValue<Tuple>> result(thread,
                                        thread->make_object_value<Tuple>(3));
        if(found == std::wstring_view::npos)
        {
            size_t original = direction == SearchDirection::Forward ? 0 : 2;
            for(size_t index = 0; index < 3; ++index)
            {
                StackRoot<TValue<String>> part(
                    thread,
                    index == original
                        ? source.value()
                        : copy_str_split_piece(thread, source.value(), {0, 0}));
                result.extract()->initialize_item_unchecked(thread, index,
                                                            part.raw_value());
            }
        }
        else
        {
            StackRoot<TValue<String>> before(
                thread,
                copy_str_split_piece(thread, source.value(), {0, found}));
            result.extract()->initialize_item_unchecked(thread, 0,
                                                        before.raw_value());
            result.extract()->initialize_item_unchecked(thread, 1,
                                                        separator.raw_value());
            StackRoot<TValue<String>> after(
                thread, copy_str_split_piece(thread, source.value(),
                                             {found + sep_size,
                                              source_size - found - sep_size}));
            result.extract()->initialize_item_unchecked(thread, 2,
                                                        after.raw_value());
        }
        return result.raw_value();
    }

    static Value native_str_partition(ThreadState *thread, Value self,
                                      Value sep_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"partition"));
        return partition_string(thread, self, sep_value,
                                SearchDirection::Forward);
    }

    static Value native_str_rpartition(ThreadState *thread, Value self,
                                       Value sep_value)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"rpartition"));
        return partition_string(thread, self, sep_value,
                                SearchDirection::Reverse);
    }

    static Value native_str_replace(ThreadState *thread, Value self,
                                    Value old_value, Value new_value,
                                    Value count_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"replace"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, old_value, L"replace old must be str"));
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, new_value, L"replace new must be str"));
        int64_t max_count = -1;
        CL_PROPAGATE_EXCEPTION(
            require_smi_index(thread, count_value,
                              L"replace count must be an integer", max_count));
        return self.get_ptr<String>()
            ->replace(thread, old_value.get_ptr<String>(),
                      new_value.get_ptr<String>(), max_count)
            .raw_value();
    }

    static Value native_str_strip(ThreadState *thread, Value self,
                                  Value chars_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"strip"));
        if(chars_value.is_none())
        {
            return self.get_ptr<String>()->strip(thread).raw_value();
        }
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, chars_value, L"strip arg must be str"));
        return self.get_ptr<String>()
            ->strip(thread, chars_value.get_ptr<String>())
            .raw_value();
    }

    static Value native_str_lstrip(ThreadState *thread, Value self,
                                   Value chars_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"lstrip"));
        if(chars_value.is_none())
        {
            return self.get_ptr<String>()->lstrip(thread).raw_value();
        }
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, chars_value, L"lstrip arg must be str"));
        return self.get_ptr<String>()
            ->lstrip(thread, chars_value.get_ptr<String>())
            .raw_value();
    }

    static Value native_str_rstrip(ThreadState *thread, Value self,
                                   Value chars_value)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"rstrip"));
        if(chars_value.is_none())
        {
            return self.get_ptr<String>()->rstrip(thread).raw_value();
        }
        CL_PROPAGATE_EXCEPTION(require_string_argument(
            thread, chars_value, L"rstrip arg must be str"));
        return self.get_ptr<String>()
            ->rstrip(thread, chars_value.get_ptr<String>())
            .raw_value();
    }

    [[nodiscard]] static Value
    native_str_join_sequence(ThreadState *thread, Value self, Value source)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"join"));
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
    native_str_join_finish(ThreadState *thread, Value self, Value sequence)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"join"));
        return join_sequence<String, cl_wchar>(
            thread, TValue<String>::from_value_assumed(self), sequence,
            [](Value item) -> std::optional<std::span<const cl_wchar>> {
                if(!has_native_layout<String>(item))
                    return std::nullopt;
                auto view =
                    string_view(TValue<String>::from_value_assumed(item));
                return std::span<const cl_wchar>(view.data(), view.size());
            },
            L"str instance", L"join() result is too long for a Python string");
    }

    static Value native_str_isalpha(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isalpha"));
        return self.get_ptr<String>()->isalpha() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_isascii(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isascii"));
        return self.get_ptr<String>()->isascii() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_isdigit(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isdigit"));
        return self.get_ptr<String>()->isdigit() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_isalnum(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isalnum"));
        return self.get_ptr<String>()->isalnum() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_islower(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"islower"));
        return self.get_ptr<String>()->islower() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_isprintable(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(
            require_str_receiver(thread, self, L"isprintable"));
        return self.get_ptr<String>()->isprintable() ? Value::True()
                                                     : Value::False();
    }

    static Value native_str_isspace(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isspace"));
        return self.get_ptr<String>()->isspace() ? Value::True()
                                                 : Value::False();
    }

    static Value native_str_isupper(ThreadState *thread, Value self)
    {
        CL_PROPAGATE_EXCEPTION(require_str_receiver(thread, self, L"isupper"));
        return self.get_ptr<String>()->isupper() ? Value::True()
                                                 : Value::False();
    }

    Value String::char_at(ThreadState *thread, int64_t py_idx) const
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
                L"IndexError", L"string index out of range");
        }
        std::wstring_view result(&data[static_cast<size_t>(normalized)], 1);
        return thread->make_object_value<String>(result).raw_value();
    }

    TValue<String>
    String::get_slice(ThreadState *thread,
                      const NormalizedNonstridedSlice &slice) const
    {
        return thread->make_object_value<String>(
            std::wstring_view(&data[static_cast<size_t>(slice.start)],
                              slice.selected_sequence_length));
    }

    TValue<String> String::get_slice(ThreadState *thread,
                                     const NormalizedGeneralSlice &slice) const
    {
        TValue<String> result =
            thread->make_object_value<String>(TValue<SMI>::from_smi(
                static_cast<int64_t>(slice.selected_sequence_length)));
        int64_t read_idx = slice.start;
        for(size_t write_idx = 0; write_idx < slice.selected_sequence_length;
            ++write_idx)
        {
            result.extract()->data[write_idx] =
                data[static_cast<size_t>(read_idx)];
            read_idx += slice.step;
        }
        result.extract()->data[slice.selected_sequence_length] = 0;
        return result;
    }

    TValue<String> String::concat(ThreadState *thread,
                                  const String *other) const
    {
        std::wstring result(data, size_t(count.extract()));
        result.append(other->data, size_t(other->count.extract()));
        return thread->make_object_value<String>(result);
    }

    TValue<String> String::capitalize(ThreadState *thread) const
    {
        std::wstring result(data, size_t(count.extract()));
        if(!result.empty())
        {
            result[0] = static_cast<wchar_t>(std::towupper(result[0]));
            for(size_t idx = 1; idx < result.size(); ++idx)
            {
                result[idx] = static_cast<wchar_t>(std::towlower(result[idx]));
            }
        }
        return thread->make_object_value<String>(result);
    }

    TValue<String> String::lower(ThreadState *thread) const
    {
        std::wstring result(data, size_t(count.extract()));
        for(wchar_t &ch: result)
        {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
        return thread->make_object_value<String>(result);
    }

    TValue<String> String::swapcase(ThreadState *thread) const
    {
        std::wstring result(data, size_t(count.extract()));
        for(wchar_t &ch: result)
        {
            if(std::iswlower(ch) != 0)
            {
                ch = static_cast<wchar_t>(std::towupper(ch));
            }
            else if(std::iswupper(ch) != 0)
            {
                ch = static_cast<wchar_t>(std::towlower(ch));
            }
        }
        return thread->make_object_value<String>(result);
    }

    TValue<String> String::upper(ThreadState *thread) const
    {
        std::wstring result(data, size_t(count.extract()));
        for(wchar_t &ch: result)
        {
            ch = static_cast<wchar_t>(std::towupper(ch));
        }
        return thread->make_object_value<String>(result);
    }

    bool String::startswith(const String *prefix) const
    {
        return startswith(prefix, 0, size_t(count.extract()));
    }

    bool String::startswith(const String *prefix, size_t start,
                            size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return false;
        }
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view prefix_view(prefix->data,
                                      size_t(prefix->count.extract()));
        std::wstring_view range = str.substr(start, end - start);
        return range.size() >= prefix_view.size() &&
               range.substr(0, prefix_view.size()) == prefix_view;
    }

    bool String::endswith(const String *suffix) const
    {
        return endswith(suffix, 0, size_t(count.extract()));
    }

    bool String::endswith(const String *suffix, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return false;
        }
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view suffix_view(suffix->data,
                                      size_t(suffix->count.extract()));
        std::wstring_view range = str.substr(start, end - start);
        return range.size() >= suffix_view.size() &&
               range.substr(range.size() - suffix_view.size()) == suffix_view;
    }

    int64_t String::find(const String *needle) const
    {
        return find(needle, 0, size_t(count.extract()));
    }

    int64_t String::find(const String *needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view needle_view(needle->data,
                                      size_t(needle->count.extract()));
        std::wstring_view range = str.substr(start, end - start);
        size_t found = range.find(needle_view);
        if(found == std::wstring_view::npos)
        {
            return -1;
        }
        return static_cast<int64_t>(start + found);
    }

    int64_t String::rfind(const String *needle) const
    {
        return rfind(needle, 0, size_t(count.extract()));
    }

    int64_t String::rfind(const String *needle, size_t start, size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return -1;
        }
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view needle_view(needle->data,
                                      size_t(needle->count.extract()));
        std::wstring_view range = str.substr(start, end - start);
        size_t found = range.rfind(needle_view);
        if(found == std::wstring_view::npos)
        {
            return -1;
        }
        return static_cast<int64_t>(start + found);
    }

    Value String::index(ThreadState *thread, const String *needle) const
    {
        return index(thread, needle, 0, size_t(count.extract()));
    }

    Value String::index(ThreadState *thread, const String *needle, size_t start,
                        size_t end) const
    {
        int64_t found = find(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"substring not found");
        }
        return Value::from_smi(found);
    }

    Value String::rindex(ThreadState *thread, const String *needle) const
    {
        return rindex(thread, needle, 0, size_t(count.extract()));
    }

    Value String::rindex(ThreadState *thread, const String *needle,
                         size_t start, size_t end) const
    {
        int64_t found = rfind(needle, start, end);
        if(found == -1)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"substring not found");
        }
        return Value::from_smi(found);
    }

    int64_t String::count_substring(const String *needle) const
    {
        return count_substring(needle, 0, size_t(count.extract()));
    }

    int64_t String::count_substring(const String *needle, size_t start,
                                    size_t end) const
    {
        assert(end <= size_t(count.extract()));
        if(start > end)
        {
            return 0;
        }
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view needle_view(needle->data,
                                      size_t(needle->count.extract()));
        std::wstring_view range = str.substr(start, end - start);
        if(needle_view.empty())
        {
            return static_cast<int64_t>(range.size() + 1);
        }
        int64_t result = 0;
        size_t pos = 0;
        while(pos <= range.size())
        {
            size_t found = range.find(needle_view, pos);
            if(found == std::wstring_view::npos)
            {
                break;
            }
            ++result;
            pos = found + needle_view.size();
        }
        return result;
    }

    TValue<String> String::removeprefix(ThreadState *thread,
                                        const String *prefix) const
    {
        if(startswith(prefix))
        {
            size_t prefix_len = size_t(prefix->count.extract());
            std::wstring_view str(data, size_t(count.extract()));
            return thread->make_object_value<String>(str.substr(prefix_len));
        }
        return thread->make_object_value<String>(
            std::wstring_view(data, size_t(count.extract())));
    }

    TValue<String> String::removesuffix(ThreadState *thread,
                                        const String *suffix) const
    {
        if(endswith(suffix))
        {
            size_t suffix_len = size_t(suffix->count.extract());
            std::wstring_view str(data, size_t(count.extract()));
            return thread->make_object_value<String>(
                str.substr(0, str.size() - suffix_len));
        }
        return thread->make_object_value<String>(
            std::wstring_view(data, size_t(count.extract())));
    }

    TValue<String> String::replace(ThreadState *thread, const String *old,
                                   const String *replacement,
                                   int64_t max_count) const
    {
        std::wstring_view str(data, size_t(count.extract()));
        std::wstring_view old_view(old->data, size_t(old->count.extract()));
        std::wstring_view replacement_view(
            replacement->data, size_t(replacement->count.extract()));

        if(max_count == 0)
        {
            return thread->make_object_value<String>(str);
        }

        std::wstring result;
        if(old_view.empty())
        {
            int64_t replacements = 0;
            if(max_count < 0 || replacements < max_count)
            {
                result.append(replacement_view);
                ++replacements;
            }
            for(wchar_t ch: str)
            {
                result.push_back(ch);
                if(max_count < 0 || replacements < max_count)
                {
                    result.append(replacement_view);
                    ++replacements;
                }
            }
            return thread->make_object_value<String>(result);
        }

        size_t pos = 0;
        int64_t replacements = 0;
        while(pos < str.size())
        {
            if(max_count >= 0 && replacements == max_count)
            {
                result.append(str.substr(pos));
                break;
            }
            size_t found = str.find(old_view, pos);
            if(found == std::wstring_view::npos)
            {
                result.append(str.substr(pos));
                break;
            }
            result.append(str.substr(pos, found - pos));
            result.append(replacement_view);
            pos = found + old_view.size();
            ++replacements;
        }
        if(str.empty())
        {
            result.append(str);
        }
        return thread->make_object_value<String>(result);
    }

    static TValue<String> strip_string(ThreadState *thread, const String *str,
                                       StripMode mode,
                                       const String *chars = nullptr)
    {
        std::wstring_view view(str->data, size_t(str->count.extract()));
        StripRange range;
        if(chars == nullptr)
        {
            range = scan_strip(view, mode, is_python_str_whitespace);
        }
        else
        {
            std::wstring_view chars_view(chars->data,
                                         size_t(chars->count.extract()));
            range = scan_strip(view, mode, [&](wchar_t ch) {
                return chars_view.find(ch) != std::wstring_view::npos;
            });
        }
        return thread->make_object_value<String>(
            std::wstring(view.substr(range.start, range.size)));
    }

    TValue<String> String::strip(ThreadState *thread) const
    {
        return strip_string(thread, this, StripMode::Both);
    }

    TValue<String> String::strip(ThreadState *thread, const String *chars) const
    {
        return strip_string(thread, this, StripMode::Both, chars);
    }

    TValue<String> String::lstrip(ThreadState *thread) const
    {
        return strip_string(thread, this, StripMode::Left);
    }

    TValue<String> String::lstrip(ThreadState *thread,
                                  const String *chars) const
    {
        return strip_string(thread, this, StripMode::Left, chars);
    }

    TValue<String> String::rstrip(ThreadState *thread) const
    {
        return strip_string(thread, this, StripMode::Right);
    }

    TValue<String> String::rstrip(ThreadState *thread,
                                  const String *chars) const
    {
        return strip_string(thread, this, StripMode::Right, chars);
    }

    template <typename Predicate>
    static bool classify_string(const String *str, Predicate predicate)
    {
        if(str->count.extract() == 0)
        {
            return false;
        }
        for(size_t idx = 0; idx < size_t(str->count.extract()); ++idx)
        {
            if(!predicate(str->data[idx]))
            {
                return false;
            }
        }
        return true;
    }

    bool String::isascii() const
    {
        for(size_t idx = 0; idx < size_t(count.extract()); ++idx)
        {
            if(data[idx] > 0x7f)
            {
                return false;
            }
        }
        return true;
    }

    bool String::isalpha() const
    {
        return classify_string(this, std::iswalpha);
    }

    bool String::isdigit() const
    {
        return classify_string(this, std::iswdigit);
    }

    bool String::isalnum() const
    {
        return classify_string(this, std::iswalnum);
    }

    static bool classify_cased_string(const String *str,
                                      int (*cased_predicate)(std::wint_t))
    {
        bool saw_cased = false;
        for(size_t idx = 0; idx < size_t(str->count.extract()); ++idx)
        {
            wchar_t ch = str->data[idx];
            if(std::iswlower(ch) != 0 || std::iswupper(ch) != 0)
            {
                saw_cased = true;
                if(cased_predicate(ch) == 0)
                {
                    return false;
                }
            }
        }
        return saw_cased;
    }

    bool String::islower() const
    {
        return classify_cased_string(this, std::iswlower);
    }

    bool String::isprintable() const
    {
        for(size_t idx = 0; idx < size_t(count.extract()); ++idx)
        {
            if(std::iswprint(data[idx]) == 0)
            {
                return false;
            }
        }
        return true;
    }

    bool String::isspace() const
    {
        return classify_string(this, is_python_str_whitespace);
    }

    bool String::isupper() const
    {
        return classify_cased_string(this, std::iswupper);
    }

    BuiltinClassDefinition make_str_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::String};
        ClassObject *cls = ClassObject::make_bootstrap_builtin_class<String>(
            vm, vm->get_or_create_interned_string_value(L"str"), 0, nullptr, 0,
            SubclassPolicy::Allowed, immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    void install_str_class_methods(VirtualMachine *vm)
    {
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> str_new_defaults(
            thread, thread->make_object_value<Tuple>(1));
        str_new_defaults.extract()->initialize_item_unchecked(
            thread, 0,
            vm->get_or_create_interned_string_value(L"").raw_value());
        StackRoot<TValue<Tuple>> str_padding_defaults(
            thread, thread->make_object_value<Tuple>(1));
        str_padding_defaults.extract()->initialize_item_unchecked(
            thread, 0,
            vm->get_or_create_interned_string_value(L" ").raw_value());
        StackRoot<TValue<Tuple>> str_strip_defaults(
            thread, thread->make_object_value<Tuple>(1));
        str_strip_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                                Value::None());
        StackRoot<TValue<Tuple>> str_start_end_defaults(
            thread, thread->make_object_value<Tuple>(2));
        str_start_end_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::None());
        str_start_end_defaults.extract()->initialize_item_unchecked(
            thread, 1, Value::None());
        StackRoot<TValue<Tuple>> str_split_defaults(
            thread, thread->make_object_value<Tuple>(2));
        str_split_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                                Value::None());
        str_split_defaults.extract()->initialize_item_unchecked(
            thread, 1, Value::from_smi(-1));
        StackRoot<TValue<Tuple>> str_replace_defaults(
            thread, thread->make_object_value<Tuple>(1));
        str_replace_defaults.extract()->initialize_item_unchecked(
            thread, 0, Value::from_smi(-1));
        static constexpr const wchar_t *prefix_start_end_names[] = {
            L"prefix", L"start", L"end"};
        static constexpr const wchar_t *suffix_start_end_names[] = {
            L"suffix", L"start", L"end"};
        static constexpr const wchar_t *sub_start_end_names[] = {
            L"sub", L"start", L"end"};
        static constexpr const wchar_t *chars_names[] = {L"chars"};
        static constexpr const wchar_t *prefix_names[] = {L"prefix"};
        static constexpr const wchar_t *suffix_names[] = {L"suffix"};
        static constexpr const wchar_t *sep_names[] = {L"sep"};
        static constexpr const wchar_t *sep_maxsplit_names[] = {L"sep",
                                                                L"maxsplit"};
        static constexpr const wchar_t *replace_names[] = {L"old", L"new",
                                                           L"count"};
        StackRoot<TValue<Tuple>> tab_defaults(
            thread, thread->make_object_value<Tuple>(1));
        tab_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                          Value::from_smi(8));
        static constexpr const wchar_t *tab_names[] = {L"tabsize"};
        BuiltinIntrinsicMethod methods[] = {
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(L"expandtabs",
                                                       native_str_expandtabs),
                              tab_defaults.value()),
                tab_names, 1, 1),
            with_defaults(builtin_intrinsic_method(L"__new__", native_str_new,
                                                   L"Create a str object."),
                          str_new_defaults.value()),
            builtin_intrinsic_method(L"__str__", native_str_str,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_str_repr,
                                     L"Return repr(self)."),
            builtin_intrinsic_method(L"__mod__", native_str_mod,
                                     L"Return self % value."),
            builtin_intrinsic_method(L"__rmod__", native_str_rmod,
                                     L"Return value % self."),
            builtin_intrinsic_method(L"__iter__", native_str_iter,
                                     L"Implement iter(self)."),
            builtin_intrinsic_method(L"__len__", native_str_len,
                                     L"Return len(self)."),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__hash__", native_str_hash,
                                         L"Return hash(self)."),
                resolve_trusted_str_hash_handler),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__add__", native_str_add,
                                         L"Return self + value."),
                resolve_trusted_str_str_resolver<StrAddOperator,
                                                 StrAddOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__eq__", native_str_compare_operator<StrEqOperator>,
                    L"Return self == value."),
                resolve_trusted_str_str_resolver<StrEqOperator, StrEqOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__ne__", native_str_compare_operator<StrNeOperator>,
                    L"Return self != value."),
                resolve_trusted_str_str_resolver<StrNeOperator, StrNeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__lt__", native_str_compare_operator<StrLtOperator>,
                    L"Return self < value."),
                resolve_trusted_str_str_resolver<StrLtOperator, StrGtOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__le__", native_str_compare_operator<StrLeOperator>,
                    L"Return self <= value."),
                resolve_trusted_str_str_resolver<StrLeOperator, StrGeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__gt__", native_str_compare_operator<StrGtOperator>,
                    L"Return self > value."),
                resolve_trusted_str_str_resolver<StrGtOperator, StrLtOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__ge__", native_str_compare_operator<StrGeOperator>,
                    L"Return self >= value."),
                resolve_trusted_str_str_resolver<StrGeOperator, StrLeOperator>),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(L"__getitem__", native_str_getitem,
                                         L"Return self[index]."),
                resolve_trusted_str_getitem_handler),
            with_defaults(
                builtin_intrinsic_method(
                    L"ljust", native_str_ljust,
                    L"Return a left-justified string of length width."),
                str_padding_defaults.value()),
            with_defaults(
                builtin_intrinsic_method(
                    L"rjust", native_str_rjust,
                    L"Return a right-justified string of length width."),
                str_padding_defaults.value()),
            with_defaults(builtin_intrinsic_method(
                              L"center", native_str_center,
                              L"Return a centered string of length width."),
                          str_padding_defaults.value()),
            builtin_intrinsic_method(
                L"zfill", native_str_zfill,
                L"Pad with zeros after an optional ASCII sign."),
            builtin_intrinsic_method(L"lower", native_str_lower,
                                     L"Return a lowercase copy."),
            builtin_intrinsic_method(L"capitalize", native_str_capitalize,
                                     L"Return a capitalized copy."),
            builtin_intrinsic_method(L"swapcase", native_str_swapcase,
                                     L"Return a case-swapped copy."),
            builtin_intrinsic_method(L"upper", native_str_upper,
                                     L"Return an uppercase copy."),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(
                        L"startswith", native_str_tailmatch<TailMatch::Prefix>,
                        L"Return whether self starts with any given prefix."),
                    str_start_end_defaults.value()),
                prefix_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(
                        L"endswith", native_str_tailmatch<TailMatch::Suffix>,
                        L"Return whether self ends with any given suffix."),
                    str_start_end_defaults.value()),
                suffix_start_end_names, 3, 1),
            with_trusted_handler_resolver(
                builtin_intrinsic_method(
                    L"__contains__", native_str_contains,
                    L"Return whether needle is a substring of self."),
                resolve_trusted_str_contains_handler),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"find", native_str_find,
                                  L"Return first substring index or -1."),
                              str_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"rfind", native_str_rfind,
                                  L"Return last substring index or -1."),
                              str_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(L"index", native_str_index,
                                             L"Return first substring index."),
                    str_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(
                    builtin_intrinsic_method(L"rindex", native_str_rindex,
                                             L"Return last substring index."),
                    str_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"count", native_str_count,
                                  L"Return number of substring occurrences."),
                              str_start_end_defaults.value()),
                sub_start_end_names, 3, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"removeprefix",
                                         native_str_removeprefix,
                                         L"Return a copy with prefix removed."),
                prefix_names, 1, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"removesuffix",
                                         native_str_removesuffix,
                                         L"Return a copy with suffix removed."),
                suffix_names, 1, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"split", native_str_split,
                                  L"Return a list of split substrings."),
                              str_split_defaults.value()),
                sep_maxsplit_names, 2, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"rsplit", native_str_rsplit,
                                  L"Return a list of split substrings."),
                              str_split_defaults.value()),
                sep_maxsplit_names, 2, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"partition", native_str_partition,
                                         L"Partition at separator."),
                sep_names, 1, 1),
            with_keyword_parameter_names(
                builtin_intrinsic_method(L"rpartition", native_str_rpartition,
                                         L"Partition at last separator."),
                sep_names, 1, 1),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"replace", native_str_replace,
                                  L"Return a copy with replacements."),
                              str_replace_defaults.value()),
                replace_names, 3, 1),
            with_defaults(
                with_keyword_parameter_names(
                    builtin_intrinsic_method(L"strip", native_str_strip,
                                             L"Return a stripped copy."),
                    chars_names, 1, 1),
                str_strip_defaults.value()),
            with_defaults(
                with_keyword_parameter_names(
                    builtin_intrinsic_method(L"lstrip", native_str_lstrip,
                                             L"Return a left-stripped copy."),
                    chars_names, 1, 1),
                str_strip_defaults.value()),
            with_defaults(
                with_keyword_parameter_names(
                    builtin_intrinsic_method(L"rstrip", native_str_rstrip,
                                             L"Return a right-stripped copy."),
                    chars_names, 1, 1),
                str_strip_defaults.value()),
            builtin_intrinsic_method(
                L"isalpha", native_str_isalpha,
                L"Return whether all chars are alphabetic."),
            builtin_intrinsic_method(L"isascii", native_str_isascii,
                                     L"Return whether all chars are ASCII."),
            builtin_intrinsic_method(L"isdigit", native_str_isdigit,
                                     L"Return whether all chars are digits."),
            builtin_intrinsic_method(
                L"isalnum", native_str_isalnum,
                L"Return whether all chars are alphanumeric."),
            builtin_intrinsic_method(
                L"islower", native_str_islower,
                L"Return whether all cased chars are lowercase."),
            builtin_intrinsic_method(
                L"isprintable", native_str_isprintable,
                L"Return whether all chars are printable."),
            builtin_intrinsic_method(
                L"isspace", native_str_isspace,
                L"Return whether all chars are whitespace."),
            builtin_intrinsic_method(
                L"isupper", native_str_isupper,
                L"Return whether all cased chars are uppercase."),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->str_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
    }

    uint64_t string_hash(TValue<String> s)
    {
        String *str = s.extract();
        uint64_t len = str->count.extract();

        cl_wchar *c = &str->data[0];
        uint64_t hash = 5381;
        for(uint64_t i = 0; i < len; ++i)
        {
            hash = hash * 33 + c[i];
        }
        return hash;
    }

    TValue<SMI> string_hash_normalized_slow(TValue<String> s)
    {
        TValue<SMI> hash = canonicalize_nonnegative_raw_hash(string_hash(s));
        s.extract()->cached_hash = Optional<TValue<SMI>>::some(hash);
        return hash;
    }

    const cl_wchar *string_as_wchar_t(TValue<String> s)
    {
        String *str = s.extract();
        cl_wchar *c = &str->data[0];
        return c;
    }

    std::wstring_view string_view(TValue<String> s)
    {
        String *str = s.extract();
        return std::wstring_view(str->data, size_t(str->count.extract()));
    }

    std::optional<TValue<String>>
    try_make_string_from_utf8(ThreadState *thread, std::string_view bytes)
    {
        std::optional<unicode::Utf8WcharLayout> layout =
            unicode::validate_utf8_for_wchar(bytes);
        if(!layout.has_value())
        {
            return std::nullopt;
        }

        String *string = thread->make_object_raw<String>(TValue<SMI>::from_smi(
            static_cast<int64_t>(layout->code_unit_count)));
        if(!unicode::decode_utf8_into_wchar(bytes, string->data,
                                            layout->code_unit_count))
        {
            return std::nullopt;
        }
        string->data[layout->code_unit_count] = 0;
        return TValue<String>::from_oop(string);
    }

    bool string_eq_slow_path(TValue<String> a, TValue<String> b)
    {

        const String *sa = a.extract();
        const String *sb = b.extract();

        if(sa->count != sb->count)
            return false;

        uint64_t len = sa->count.extract();

        for(uint64_t i = 0; i < len; ++i)
        {
            if(sa->data[i] != sb->data[i])
                return false;
        }
        return true;
    }

    int string_compare(TValue<String> a, TValue<String> b)
    {
        if(a.raw_value().as.integer == b.raw_value().as.integer)
        {
            return 0;
        }

        const String *sa = a.extract();
        const String *sb = b.extract();
        uint64_t a_len = sa->count.extract();
        uint64_t b_len = sb->count.extract();
        uint64_t min_len = std::min(a_len, b_len);
        for(uint64_t i = 0; i < min_len; ++i)
        {
            if(sa->data[i] < sb->data[i])
            {
                return -1;
            }
            if(sa->data[i] > sb->data[i])
            {
                return 1;
            }
        }
        if(a_len < b_len)
        {
            return -1;
        }
        if(a_len > b_len)
        {
            return 1;
        }
        return 0;
    }

    void install_str_helpers(VirtualMachine *vm, ModuleObject *module)
    {
        BuiltinIntrinsicMethod helpers[] = {
            builtin_intrinsic_method(L"_clover_str_splitlines_impl",
                                     native_str_splitlines),
            builtin_intrinsic_method(L"_clover_str_join_sequence",
                                     native_str_join_sequence),
            builtin_intrinsic_method(L"_clover_str_join_finish",
                                     native_str_join_finish)};
        for(const auto &helper: helpers)
        {
            auto function = unwrap_bootstrap_expected(
                vm, make_intrinsic_function(vm, helper), "creating str helper");
            unwrap_bootstrap_expected(
                vm,
                module->set_own_property(
                    vm->get_default_thread(),
                    vm->get_or_create_interned_string_value(helper.name),
                    function.raw_value()),
                "installing str helper");
        }
    }

    void install_str_python_methods(VirtualMachine *vm, ModuleObject *module)
    {
        const wchar_t *names[] = {L"join", L"splitlines"};
        const wchar_t *helpers[] = {L"_clover_str_join",
                                    L"_clover_str_splitlines"};
        for(size_t n = 0; n < std::size(names); ++n)
        {
            Value function = module->get_own_property(
                vm->get_or_create_interned_string_value(helpers[n]));
            if(!has_native_layout<Function>(function))
                fatal("missing str Python method");
            bool stored = vm->str_class()->define_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(names[n]), function,
                descriptor_flag(DescriptorFlag::ReadOnly) |
                    descriptor_flag(DescriptorFlag::StableSlot));
            assert(stored);
            (void)stored;
        }
    }
}  // namespace cl
