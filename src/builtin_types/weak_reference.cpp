#include "builtin_types/weak_reference.h"

#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "runtime/exception_propagation.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <iterator>
#include <utility>

namespace cl
{
    static gc::WeakRepairResult repair_weak_target(Instance *&target,
                                                   WeakResolver resolver)
    {
        if(!target)
            return gc::WeakRepairResult::Complete;
        WeakResolution resolution = resolver(target);
        switch(resolution.state)
        {
            case gc::WeakState::Resolved:
                HeapReferenceSlot(&target).rewrite_pointer(resolution.target);
                return gc::WeakRepairResult::Complete;
            case gc::WeakState::Pending:
                return gc::WeakRepairResult::Pending;
            case gc::WeakState::Dead:
                target = nullptr;
                return gc::WeakRepairResult::Complete;
        }
        __builtin_unreachable();
    }

    void WeakReference::visit_weak_reference_units(HeapObject *object,
                                                   WeakUnitVisitor visitor)
    {
        auto *ref = static_cast<WeakReference *>(object);
        visitor(WeakRepairUnit::bind<repair_weak_target>(ref->target_));
    }

    [[nodiscard]] static Value weakref_new(ThreadState *thread, Value cls,
                                           Value target, Value callback)
    {
        if(cls != Value::from_oop(thread->class_for_native_layout(
                      NativeLayoutId::WeakReference)))
            return thread->set_pending_builtin_exception_string(
                L"TypeError",
                L"ReferenceType.__new__ expects ReferenceType as cls");
        if(!has_native_layout<Instance>(target) ||
           native_cast<Instance>(target)->get_shape()->get_class() ==
               thread->get_machine()->object_class())
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"cannot create weak reference to this object");
        if(!callback.is_none())
            return thread->set_pending_builtin_exception_string(
                L"NotImplementedError",
                L"weak reference callbacks are not supported");
        StackRoot<TValue<Instance>> instance(
            thread, TValue<Instance>::from_value_assumed(target));
        return thread->make_object_value<WeakReference>(instance.extract())
            .raw_value();
    }

    [[nodiscard]] static Value weakref_call(ThreadState *thread, Value self)
    {
        auto ref = CL_TRY(TValue<WeakReference>::from_value_or_raise(
            thread, self, L"TypeError",
            L"ReferenceType.__call__ expects a weak reference receiver"));
        return ref.extract()->dereference();
    }

    Value WeakReference::hash(ThreadState *thread, Value self)
    {
        StackRoot<TValue<WeakReference>> ref(
            thread,
            CL_TRY(TValue<WeakReference>::from_value_or_raise(
                thread, self, L"TypeError",
                L"ReferenceType.__hash__ expects a weak reference receiver")));
        if(ref.extract()->has_cached_hash_)
            return Value::from_smi(ref.extract()->cached_hash_);
        if(!ref.extract()->target_)
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"weak object has gone away");
        StackRoot<TValue<Instance>> target(
            thread, TValue<Instance>::from_oop(ref.extract()->target_));
        auto result = CL_TRY(thread->hash_value(target.raw_value()));
        ref.extract()->cached_hash_ = result.extract();
        ref.extract()->has_cached_hash_ = true;
        return result.raw_value();
    }

    BuiltinClassDefinition make_weak_reference_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId layouts[] = {
            NativeLayoutId::WeakReference};
        auto *cls = ClassObject::make_builtin_class<WeakReference>(
            vm, vm->get_or_create_interned_string_value(L"ReferenceType"), 0,
            nullptr, 0, vm->object_class(), SubclassPolicy::Disallowed,
            immutable_shape_flags());
        return builtin_class_definition(cls, layouts,
                                        BuiltinsVisibility::Internal);
    }

    void install_weak_reference_methods(VirtualMachine *vm,
                                        ModuleObject *module)
    {
        auto *cls = vm->class_for_native_layout(NativeLayoutId::WeakReference);
        ThreadState *thread = vm->get_default_thread();
        StackRoot<TValue<Tuple>> defaults(thread,
                                          thread->make_object_value<Tuple>(1));
        defaults.extract()->initialize_item_unchecked(thread, 0, Value::None());
        const BuiltinIntrinsicMethod methods[] = {
            with_defaults(builtin_intrinsic_method(L"__new__", weakref_new),
                          defaults.value()),
            builtin_intrinsic_method(L"__call__", weakref_call),
            builtin_intrinsic_method(L"__hash__", WeakReference::hash),
        };
        unwrap_bootstrap_expected(vm,
                                  install_builtin_intrinsic_methods(
                                      vm, cls, methods, std::size(methods)),
                                  "installing weak reference intrinsics");
        constexpr DescriptorFlags flags =
            descriptor_flag(DescriptorFlag::ReadOnly) |
            descriptor_flag(DescriptorFlag::StableSlot);
        if(!cls->define_own_property(
               thread, vm->get_or_create_interned_string_value(L"__callback__"),
               Value::None(), flags))
            fatal("failed to install weak reference callback attribute");
        for(auto [name, helper]: {std::pair{L"__eq__", L"_clover_weakref_eq"},
                                  std::pair{L"__ne__", L"_clover_weakref_ne"}})
        {
            Value method = module->get_own_property(
                vm->get_or_create_interned_string_value(helper));
            if(!has_native_layout<Function>(method) ||
               !cls->define_own_property(
                   thread, vm->get_or_create_interned_string_value(name),
                   method, flags))
                fatal("failed to install weak reference comparison");
        }
    }
}  // namespace cl
