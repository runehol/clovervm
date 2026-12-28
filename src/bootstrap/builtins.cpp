#include "bootstrap/builtins.h"

#include "builtin_types/bytes.h"
#include "builtin_types/int.h"
#include "builtin_types/list.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/attr.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/shape.h"
#include "object_model/typed_value.h"
#include "runtime/exception_propagation.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

namespace cl
{
    [[nodiscard]] static Value builtin_validate_length(ThreadState *thread,
                                                       Value result)
    {
        int64_t length = CL_TRY(validate_length_result(thread, result));
        return CL_TRY(int_value_from_int64(thread, length));
    }

    [[nodiscard]] static Value builtin_round(ThreadState *thread, Value number,
                                             Value ndigits)
    {
        StackRoot<> receiver(thread, number);
        StackRoot<> precision(thread, ndigits);
        TValue<String> name =
            thread->get_machine()->get_or_create_interned_string_value(
                L"__round__");
        Value result = call_special_method(
            *thread, receiver.value(), name,
            precision.value().is_none() ? Value::not_present()
                                        : precision.value(),
            MissingSpecialMethod::ReturnNotPresentOnLookupMiss);
        if(result.is_not_present())
        {
            std::wstring message = L"type ";
            message.append(string_view(
                thread->class_of_value(receiver.value())->get_name()));
            message += L" doesn't define __round__ method";
            return thread->set_pending_builtin_exception_string(
                L"TypeError", message.c_str());
        }
        return result;
    }

    [[nodiscard]] static Value
    classinfo_matches(ThreadState *thread, ClassObject *cls, Value classinfo,
                      const wchar_t *invalid_classinfo_message)
    {
        if(has_native_layout<ClassObject>(classinfo))
        {
            return is_subclass_of(
                       cls, TValue<ClassObject>::from_value_assumed(classinfo)
                                .extract())
                       ? Value::True()
                       : Value::False();
        }
        if(has_native_layout<Tuple>(classinfo))
        {
            Tuple *tuple = classinfo.get_ptr<Tuple>();
            for(size_t idx = 0; idx < tuple->size(); ++idx)
            {
                Value result =
                    classinfo_matches(thread, cls, tuple->item_unchecked(idx),
                                      invalid_classinfo_message);
                if(result != Value::False())
                {
                    return result;
                }
            }
            return Value::False();
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", invalid_classinfo_message);
    }

    // Exact runtime identity, independent of Python attribute lookup.
    static Value builtin_runtime_type(ThreadState *thread, Value obj)
    {
        return Value::from_oop(thread->class_of_value(obj));
    }

    static Value builtin_isinstance(ThreadState *thread, Value obj,
                                    Value classinfo)
    {
        return classinfo_matches(
            thread, thread->class_of_value(obj), classinfo,
            L"isinstance() arg 2 must be a type or tuple of types");
    }

    static Value builtin_issubclass(ThreadState *thread, Value cls_value,
                                    Value classinfo)
    {
        if(!has_native_layout<ClassObject>(cls_value))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"issubclass() arg 1 must be a type");
        }
        ClassObject *cls =
            TValue<ClassObject>::from_value_assumed(cls_value).extract();
        return classinfo_matches(
            thread, cls, classinfo,
            L"issubclass() arg 2 must be a type or tuple of types");
    }

    static Value require_attribute_name(ThreadState *thread, Value name)
    {
        if(!has_native_layout<String>(name))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"attribute name must be str");
        }
        return Value::None();
    }

    static Value builtin_getattr(ThreadState *thread, Value obj, Value name)
    {
        CL_PROPAGATE_EXCEPTION(require_attribute_name(thread, name));
        Value result =
            load_attr(thread, obj, TValue<String>::from_value_assumed(name));
        if(result.is_not_present())
        {
            return thread->set_pending_builtin_exception_string(
                L"AttributeError", L"object has no such attribute");
        }
        return result;
    }

    [[nodiscard]] static Value builtin_read_attr(ThreadState *thread, Value obj,
                                                 Value name)
    {
        CL_PROPAGATE_EXCEPTION(require_attribute_name(thread, name));
        AttributeReadDescriptor read = resolve_attr_value_read_descriptor(
            thread, obj, TValue<String>::from_value_assumed(name));
        Value result = execute_attribute_read(*thread, obj, read);
        if(!result.is_not_present())
        {
            return result;
        }
        return thread->set_pending_builtin_exception_string(
            L"AttributeError", L"object has no such attribute");
    }

    [[nodiscard]] static Value builtin_setattr(ThreadState *thread, Value obj,
                                               Value name, Value value)
    {
        CL_PROPAGATE_EXCEPTION(require_attribute_name(thread, name));
        if(CL_TRY(store_attr(thread, obj,
                             TValue<String>::from_value_assumed(name), value)))
        {
            return Value::None();
        }
        return thread->set_pending_builtin_exception_string(
            L"AttributeError", L"cannot set attribute");
    }

    [[nodiscard]] static Value builtin_delattr(ThreadState *thread, Value obj,
                                               Value name)
    {
        CL_PROPAGATE_EXCEPTION(require_attribute_name(thread, name));
        if(CL_TRY(delete_attr(thread, obj,
                              TValue<String>::from_value_assumed(name))))
        {
            return Value::None();
        }
        return thread->set_pending_builtin_exception_string(
            L"AttributeError", L"object has no such attribute");
    }

    static Value builtin_callable(ThreadState *thread, Value obj)
    {
        return is_callable(thread, obj) ? Value::True() : Value::False();
    }

    template <unsigned DigitBits>
    [[nodiscard]] static Value builtin_int_base(ThreadState *thread,
                                                Value value)
    {
        return int_to_base_string<DigitBits>(thread, value);
    }

    static Value builtin_ord(ThreadState *thread, Value obj)
    {
        if(has_native_layout<String>(obj))
        {
            String *str = obj.get_ptr<String>();
            if(str->count.extract() != 1)
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"ord() expected string of length 1");
            }
            return Value::from_smi(static_cast<int64_t>(str->data[0]));
        }
        if(has_native_layout<Bytes>(obj))
        {
            Bytes *bytes = obj.get_ptr<Bytes>();
            if(bytes->count.extract() != 1)
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"ord() expected string of length 1");
            }
            return Value::from_smi(bytes->data[0]);
        }
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"ord() expected string of length 1");
    }

    static Value builtin_chr(ThreadState *thread, Value code_value)
    {
        int64_t code;
        if(code_value.is_smi())
        {
            code = code_value.get_smi();
        }
        else
        {
            if(!is_intlike_value(code_value))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"chr() arg must be an integer");
            }
            SmiViewStorage value_storage;
            SmiViewStorage lower_storage;
            SmiViewStorage upper_storage;
            ConstBigIntView value_view =
                intlike_value_bigint_view(code_value, &value_storage);
            ConstBigIntView lower = smi_bigint_view(0, &lower_storage);
            ConstBigIntView upper = smi_bigint_view(0x10ffff, &upper_storage);
            if(compare_bigint(value_view, lower) < 0 ||
               compare_bigint(value_view, upper) > 0)
            {
                return thread->set_pending_builtin_exception_string(
                    L"ValueError", L"chr() arg not in range(0x110000)");
            }
            TValue<SMI> smi =
                CL_TRY(try_intlike_value_to_smi(thread, code_value));
            code = smi.extract();
        }
        if(code < 0 || code > 0x10ffff)
        {
            return thread->set_pending_builtin_exception_string(
                L"ValueError", L"chr() arg not in range(0x110000)");
        }
        std::wstring result(1, static_cast<wchar_t>(code));
        return thread->make_object_value<String>(result).raw_value();
    }

    static void append_unique_dir_name(std::vector<std::wstring> &names,
                                       Value name_value)
    {
        if(!has_native_layout<String>(name_value))
        {
            return;
        }
        std::wstring name =
            string_as_wchar_t(TValue<String>::from_value_assumed(name_value));
        if(std::find(names.begin(), names.end(), name) == names.end())
        {
            names.push_back(name);
        }
    }

    static void collect_own_dir_names(std::vector<std::wstring> &names,
                                      Object *object)
    {
        Shape *shape = object->get_shape();
        for(uint32_t idx = 0; idx < shape->present_count(); ++idx)
        {
            append_unique_dir_name(names,
                                   shape->get_property_name(idx).raw_value());
        }
    }

    static void collect_mro_dir_names(std::vector<std::wstring> &names,
                                      ClassObject *cls)
    {
        Value mro_value = cls->get_mro_value();
        if(!has_native_layout<Tuple>(mro_value))
        {
            collect_own_dir_names(names, cls);
            return;
        }
        Tuple *mro = mro_value.get_ptr<Tuple>();
        for(size_t idx = 0; idx < mro->size(); ++idx)
        {
            Value cls_value = mro->item_unchecked(idx);
            if(has_native_layout<ClassObject>(cls_value))
            {
                collect_own_dir_names(
                    names, TValue<ClassObject>::from_value_assumed(cls_value)
                               .extract());
            }
        }
    }

    static Value builtin_dir(ThreadState *thread, Value obj)
    {
        std::vector<std::wstring> names;
        if(obj.is_ptr())
        {
            collect_own_dir_names(names, obj.get_ptr<Object>());
        }

        if(has_native_layout<ClassObject>(obj))
        {
            collect_mro_dir_names(
                names, TValue<ClassObject>::from_value_assumed(obj).extract());
        }
        else
        {
            collect_mro_dir_names(names, thread->class_of_value(obj));
        }

        std::sort(names.begin(), names.end());
        List *list = thread->make_object_raw<List>();
        for(const std::wstring &name: names)
        {
            list->append(thread, thread->get_machine()
                                     ->get_or_create_interned_string_value(name)
                                     .raw_value());
        }
        return Value::from_oop(list);
    }

    static void install_builtin_function_binding(VirtualMachine *vm,
                                                 ModuleObject *module,
                                                 const wchar_t *name,
                                                 Value value)
    {
        bool installed = unwrap_bootstrap_expected(
            vm,
            module->set_own_property(
                vm->get_default_thread(),
                vm->get_or_create_interned_string_value(name), value),
            "installing module binding");
        assert(installed);
        (void)installed;
    }

    Expected<void>
    install_builtin_function_bindings(VirtualMachine *vm,
                                      ModuleObject *implementation_module)
    {
        install_builtin_function_binding(
            vm, vm->global_builtins_module().extract(),
            L"__clover_runtime_type__",
            CL_TRY(make_intrinsic_function(vm, builtin_runtime_type))
                .raw_value());
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> round_defaults(
            thread, thread->make_object_value<Tuple>(1));
        round_defaults.extract()->initialize_item_unchecked(thread, 0,
                                                            Value::None());
        static constexpr const wchar_t *round_names[] = {L"number", L"ndigits"};
        const BuiltinIntrinsicMethod functions[] = {
            builtin_intrinsic_method(L"isinstance", builtin_isinstance),
            builtin_intrinsic_method(L"issubclass", builtin_issubclass),
            builtin_intrinsic_method(L"setattr", builtin_setattr),
            builtin_intrinsic_method(L"delattr", builtin_delattr),
            builtin_intrinsic_method(L"callable", builtin_callable),
            builtin_intrinsic_method(L"bin", builtin_int_base<1>),
            builtin_intrinsic_method(L"oct", builtin_int_base<3>),
            builtin_intrinsic_method(L"hex", builtin_int_base<4>),
            builtin_intrinsic_method(L"ord", builtin_ord),
            builtin_intrinsic_method(L"chr", builtin_chr),
            with_keyword_parameter_names(
                with_defaults(builtin_intrinsic_method(
                                  L"round", builtin_round,
                                  L"Round a number to a given precision."),
                              round_defaults.value()),
                round_names, 2, 0),
        };
        const auto metadata = NativeFunctionMetadata::for_builtin_module(
            *vm->global_builtins_module().extract());
        for(const auto &function: functions)
        {
            install_builtin_function_binding(
                vm, vm->global_builtins_module().extract(), function.name,
                CL_TRY(make_intrinsic_function(vm, function, metadata))
                    .raw_value());
        }
        install_builtin_function_binding(
            vm, implementation_module, L"_clover_builtin_getattr",
            CL_TRY(make_intrinsic_function(vm, builtin_getattr)).raw_value());
        install_builtin_function_binding(
            vm, implementation_module, L"_clover_builtin_read_attr",
            CL_TRY(make_intrinsic_function(vm, builtin_read_attr)).raw_value());
        install_builtin_function_binding(
            vm, implementation_module, L"_clover_builtin_dir",
            CL_TRY(make_intrinsic_function(vm, builtin_dir)).raw_value());
        install_builtin_function_binding(
            vm, implementation_module, L"_clover_builtin_validate_length",
            CL_TRY(make_intrinsic_function(vm, builtin_validate_length))
                .raw_value());
        return Expected<void>::ok();
    }
}  // namespace cl
