#include "object_model/class_method.h"
#include "memory/root.h"

#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "object_model/bound_method.h"
#include "object_model/class_object.h"
#include "object_model/native_function.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <iterator>

namespace cl
{
    [[nodiscard]] static Value class_method_new(ThreadState *thread, Value cls,
                                                Value wrapped)
    {
        if(cls != Value::from_oop(thread->class_for_native_layout(
                      NativeLayoutId::ClassMethod)))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"classmethod.__new__ expects classmethod as cls");
        }
        return thread->make_object_value<ClassMethod>(wrapped).raw_value();
    }

    [[nodiscard]] static Value class_method_get(ThreadState *thread, Value self,
                                                Value obj, Value owner)
    {
        auto method = CL_TRY(TValue<ClassMethod>::from_value_or_raise(
            thread, self, L"TypeError",
            L"classmethod.__get__ expects a classmethod receiver"));
        if(owner.is_none())
        {
            if(obj.is_none())
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"__get__(None, None) is invalid");
            }
            owner = Value::from_oop(thread->class_of_value(obj));
        }
        return make_bound_method(thread, method.extract()->wrapped(), owner)
            .raw_value();
    }

    BuiltinClassDefinition make_class_method_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId layouts[] = {
            NativeLayoutId::ClassMethod};
        auto *cls = ClassObject::make_builtin_class<ClassMethod>(
            vm, vm->get_or_create_interned_string_value(L"classmethod"),
            ClassMethod::kInlineSlotCount, nullptr, 0, vm->object_class(),
            SubclassPolicy::Disallowed, immutable_shape_flags());
        constexpr DescriptorFlags flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        BuiltinInstanceShapeBuilder(vm, cls,
                                    BuiltinInstanceShapeDefaults::DunderClass,
                                    ClassMethod::kInlineSlotCount)
            .add_slot(vm->get_or_create_interned_string_value(L"__func__"),
                      ClassMethod::kWrappedSlot, flags)
            .install(immutable_shape_flags());
        return builtin_class_definition(cls, layouts,
                                        BuiltinsVisibility::Public);
    }

    void install_class_method_class_methods(VirtualMachine *vm)
    {
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> defaults(thread,
                                          thread->make_object_value<Tuple>(1));
        defaults.extract()->initialize_item_unchecked(thread, 0, Value::None());
        const BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__new__", class_method_new,
                                     L"Create a class method descriptor."),
            with_defaults(builtin_intrinsic_method(
                              L"__get__", class_method_get,
                              L"Return a method bound to the class."),
                          defaults.value()),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(
                vm, vm->class_for_native_layout(NativeLayoutId::ClassMethod),
                methods, std::size(methods)),
            "installing classmethod intrinsics");
    }
}  // namespace cl
