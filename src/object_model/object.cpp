#include "object_model/object.h"
#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/string_builder.h"
#include "bytecode/code_object_builder.h"
#include "compiler/scope.h"
#include "gc/write_barrier.h"
#include "object_model/attr.h"
#include "object_model/attribute_descriptor.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/overflow_slots.h"
#include "object_model/shape.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include "object_model/value_string.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <algorithm>
#include <iterator>

namespace cl
{
    namespace
    {
        AttributeWriteDescriptor
        lookup_existing_own_property_write_descriptor(Object *object,
                                                      TValue<String> name)
        {
            Shape *current_shape = object->get_shape();
            int32_t descriptor_idx =
                current_shape->lookup_descriptor_index(name);
            if(descriptor_idx < 0)
            {
                return AttributeWriteDescriptor::not_found();
            }

            if(!current_shape->allows_attribute_updates())
            {
                return AttributeWriteDescriptor::disallowed();
            }

            DescriptorInfo info =
                current_shape->get_descriptor_info(descriptor_idx);
            if(info.has_flag(DescriptorFlag::SpecialMutate))
            {
                switch(info.special_kind())
                {
                    case DescriptorSpecialKind::ModuleBuiltins:
                        {
                            if(!has_native_layout<ModuleObject>(object))
                            {
                                return AttributeWriteDescriptor::disallowed();
                            }
                            native_cast<ModuleObject>(object)
                                ->invalidate_module_builtins_binding_validity_cell();
                            return AttributeWriteDescriptor::found(
                                AttributeMutationPlan::store_existing(
                                    nullptr, info.storage_location()));
                        }
                    case DescriptorSpecialKind::ShapeClass:
                        return AttributeWriteDescriptor::found(
                            AttributeMutationPlan::change_class());
                    case DescriptorSpecialKind::SlotDict:
                        return AttributeWriteDescriptor::read_only();
                    case DescriptorSpecialKind::None:
                        break;
                }
                __builtin_unreachable();
            }

            if(info.has_flag(DescriptorFlag::ReadOnly))
            {
                return AttributeWriteDescriptor::read_only();
            }

            return AttributeWriteDescriptor::found(
                AttributeMutationPlan::store_existing(nullptr,
                                                      info.storage_location()));
        }

        AttributeDeleteDescriptor
        lookup_existing_own_property_delete_descriptor(ThreadState *thread,
                                                       Object *object,
                                                       TValue<String> name)
        {
            Shape *current_shape = object->get_shape();
            if(!current_shape->allows_attribute_add_delete())
            {
                return AttributeDeleteDescriptor::disallowed();
            }

            int32_t descriptor_idx =
                current_shape->lookup_descriptor_index(name);
            if(descriptor_idx < 0)
            {
                return AttributeDeleteDescriptor::not_found();
            }

            DescriptorInfo info =
                current_shape->get_descriptor_info(descriptor_idx);
            if(info.has_flag(DescriptorFlag::SpecialMutate))
            {
                switch(info.special_kind())
                {
                    case DescriptorSpecialKind::ModuleBuiltins:
                        {
                            if(!has_native_layout<ModuleObject>(object))
                            {
                                return AttributeDeleteDescriptor::disallowed();
                            }
                            native_cast<ModuleObject>(object)
                                ->invalidate_module_builtins_binding_validity_cell();
                            Shape *next_shape =
                                current_shape->derive_transition(
                                    thread, name, ShapeTransitionVerb::Delete);
                            return AttributeDeleteDescriptor::found(
                                AttributeMutationPlan::delete_own_property(
                                    next_shape, info.storage_location()));
                        }
                    case DescriptorSpecialKind::ShapeClass:
                    case DescriptorSpecialKind::SlotDict:
                        return AttributeDeleteDescriptor::read_only();
                    case DescriptorSpecialKind::None:
                        break;
                }
                __builtin_unreachable();
            }

            if(info.has_flag(DescriptorFlag::ReadOnly))
            {
                return AttributeDeleteDescriptor::read_only();
            }

            Shape *next_shape = current_shape->derive_transition(
                thread, name, ShapeTransitionVerb::Delete);
            return AttributeDeleteDescriptor::found(
                AttributeMutationPlan::delete_own_property(
                    next_shape, info.storage_location()));
        }

    }  // namespace

    BuiltinClassDefinition make_object_class(VirtualMachine *vm)
    {
        static constexpr NativeLayoutId native_layout_ids[] = {
            NativeLayoutId::Instance};
        ClassObject *cls = ClassObject::make_bootstrap_builtin_class<Instance>(
            vm, vm->get_or_create_interned_string_value(L"object"), 0, nullptr,
            0, SubclassPolicy::Allowed, immutable_shape_flags());
        return builtin_class_definition(cls, native_layout_ids,
                                        BuiltinsVisibility::Public);
    }

    static Value native_object_repr(ThreadState *thread, Value self)
    {
        if(self.is_vm_sentinel())
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"object.__repr__ expects an object receiver");
        }

        TValue<String> class_name = thread->class_of_value(self)->get_name();
        StringBuilder builder;
        builder.append_char(L'<');
        builder.append_string(class_name);
        builder.append_c_str(L" object>");
        return builder.finish(thread);
    }

    static Value native_object_str(ThreadState *thread, Value self)
    {
        if(self.is_vm_sentinel())
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"object.__str__ expects an object receiver");
        }
        return value_to_repr_string(thread, self);
    }

    static Value native_object_eq(ThreadState *thread, Value self, Value other)
    {
        if(self.is_vm_sentinel())
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"object.__eq__ expects an object receiver");
        }
        return self == other ? Value::True() : Value::NotImplemented();
    }

    [[nodiscard]] static Value
    object_not_equal_receiver_error(ThreadState *thread)
    {
        return thread->set_pending_builtin_exception_string(
            L"TypeError", L"object.__ne__ expects an object receiver");
    }

    static Expected<TValue<Function>>
    make_object_not_equal_function(VirtualMachine *vm, TValue<String> name)
    {
        Scope *scope = vm->make_immortal_internal_raw<Scope>(
            vm->get_default_thread(), nullptr);
        CodeObjectBuilder code(vm, nullptr, vm->global_builtins_module(), scope,
                               name);
        code.configure_positional_function(2);
        code.function_signature().n_pos_or_kw_parameters = 0;
        uint8_t object_class =
            CL_TRY(code.allocate_constant(Value::from_oop(vm->object_class())));
        uint8_t eq_name = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"__eq__").raw_value()));
        uint8_t type_error = CL_TRY(code.allocate_constant(Value::from_oop(
            vm->get_default_thread()->class_for_builtin_name(L"TypeError"))));
        uint8_t missing_eq = CL_TRY(code.allocate_constant(
            vm->get_or_create_interned_string_value(L"object has no __eq__")
                .raw_value()));
        uint8_t not_implemented =
            CL_TRY(code.allocate_constant(Value::NotImplemented()));
        NativeFunctionTarget receiver_error;
        receiver_error.fixed0 = object_not_equal_receiver_error;
        uint8_t receiver_error_idx =
            CL_TRY(code.add_native_function_target(receiver_error));
        JumpTarget receiver_ok(&code);
        CL_TRY(code.emit_ldar(0, 0));
        CL_TRY(code.emit_is_instance_of_known_class(0, object_class));
        CL_TRY(code.emit_jump_if_true(0, receiver_ok));
        CL_TRY(code.emit_call_intrinsic(0, Bytecode::CallIntrinsic0,
                                        receiver_error_idx));
        CL_TRY(code.emit_return_or_raise_exception(0));
        CL_TRY(receiver_ok.resolve());
        {
            // Special lookup ignores instance shadows. Call just the receiver's
            // __eq__; the outer inequality walk owns reflected continuation.
            CodeObjectBuilder::TemporaryReg args(code, 2,
                                                 RegisterAlignment::CallFrame);
            CL_TRY(code.emit_mov(0, args, 0));
            CL_TRY(code.emit_mov(0, args + 1, 1));
            CL_TRY(code.emit_call_special_method(0, args, eq_name, 1,
                                                 type_error, missing_eq));
        }
        {
            CodeObjectBuilder::TemporaryReg result(code);
            CL_TRY(code.emit_star(0, result));
            CL_TRY(code.emit_lda_constant(0, not_implemented));
            CL_TRY(code.emit_operator_reg(0, Bytecode::TestIs, result,
                                          OperatorBytecodeFormat::Plain));
            JumpTarget invert(&code);
            CL_TRY(code.emit_jump_if_false(0, invert));
            CL_TRY(code.emit_ldar(0, result));
            CL_TRY(code.emit_return(0));
            CL_TRY(invert.resolve());
            CL_TRY(code.emit_ldar(0, result));
            CL_TRY(code.emit_to_bool_not(0));
            CL_TRY(code.emit_return(0));
        }
        TValue<CodeObject> object =
            TValue<CodeObject>::from_oop(CL_TRY(code.finalize()));
        return Expected<TValue<Function>>::ok(
            vm->make_immortal_object_value<Function>(
                object,
                Optional<TValue<String>>::some(
                    vm->get_or_create_interned_string_value(
                        L"Return self != value.")),
                Optional<TValue<Tuple>>::none(),
                Optional<TValue<Tuple>>::none(),
                NativeFunctionMetadata::for_builtin_method(
                    vm, *vm->object_class(), name)));
    }

    void install_object_class_methods(VirtualMachine *vm)
    {
        BuiltinIntrinsicMethod methods[] = {
            builtin_intrinsic_method(L"__eq__", native_object_eq,
                                     L"Return self == value."),
            builtin_intrinsic_method(L"__str__", native_object_str,
                                     L"Return str(self)."),
            builtin_intrinsic_method(L"__repr__", native_object_repr,
                                     L"Return repr(self)."),
        };
        unwrap_bootstrap_expected(
            vm,
            install_builtin_intrinsic_methods(vm, vm->object_class(), methods,
                                              std::size(methods)),
            "installing intrinsic methods");
        TValue<String> name =
            vm->get_or_create_interned_string_value(L"__ne__");
        TValue<Function> not_equal = unwrap_bootstrap_expected(
            vm, make_object_not_equal_function(vm, name),
            "creating object inequality");
        bool stored = vm->object_class()->define_own_property(
            vm->get_default_thread(), name, not_equal.raw_value(),
            descriptor_flag(DescriptorFlag::ReadOnly) |
                descriptor_flag(DescriptorFlag::StableSlot));
        assert(stored);
        (void)stored;
    }

    void Object::install_bootstrap_class(ThreadState *thread,
                                         ClassObject *new_cls)
    {
        assert(new_cls != nullptr);
        assert(new_cls->instance_native_layout_id() == native_layout_id());
        if(shape == nullptr)
        {
            set_shape(thread, new_cls->get_instance_root_shape());
            return;
        }
        set_shape(thread, shape->clone_with_class(
                              TValue<ClassObject>::from_oop(new_cls)));
    }

    void Object::set_shape(ThreadState *thread, Shape *new_shape)
    {
        Shape *old_shape = shape;
        assert(new_shape != nullptr);
        assert(native_inline_slot_capacity_is_valid(
            native_layout_id(), new_shape->get_inline_slot_capacity()));
        ClassObject *cls = new_shape->get_class();
        assert(cls != nullptr);
        // Class construction starts with a self-labelled Shape; installing
        // the metaclass replaces that label before the class is published.
        bool bootstrap_class_shape =
            old_shape == nullptr && cls == this &&
            native_layout_id() == NativeLayoutId::ClassObject;
        assert(bootstrap_class_shape ||
               cls->instance_native_layout_id() == native_layout_id());
        assert(bootstrap_class_shape ||
               cls->get_instance_inline_slot_capacity() ==
                   new_shape->get_inline_slot_capacity());
        (void)bootstrap_class_shape;
        (void)cls;
        assert(native_layout_id() != NativeLayoutId::Instance ||
               old_shape == nullptr ||
               old_shape->get_inline_slot_capacity() ==
                   new_shape->get_inline_slot_capacity());
        assert(old_shape == nullptr ||
               !old_shape->has_flag(ShapeFlag::IsImmutable) ||
               old_shape == new_shape);
        // GC-invariant: Shapes are always allocated old.
        shape = new_shape;
        ensure_storage_for_shape(thread, new_shape);

        if(old_shape != nullptr && old_shape != new_shape &&
           new_shape != nullptr &&
           new_shape->has_flag(ShapeFlag::IsClassObject))
        {
            native_cast<ClassObject>(this)->invalidate_lookup_validity_cells();
        }
        if(old_shape != nullptr && old_shape != new_shape &&
           new_shape != nullptr &&
           new_shape->has_flag(ShapeFlag::IsModuleObject))
        {
            native_cast<ModuleObject>(this)
                ->invalidate_module_lookup_validity_cells();
        }
    }

    Value Object::get_own_property(TValue<String> name) const
    {
        StorageLocation location = get_shape()->resolve_present_property(name);
        if(!location.is_found())
        {
            return Value::not_present();
        }

        return read_storage_location(location);
    }

    AttributeReadDescriptor
    Object::lookup_own_attribute_descriptor(TValue<String> name) const
    {
        StorageLocation location = get_shape()->resolve_present_property(name);
        if(!location.is_found())
        {
            return AttributeReadDescriptor::not_found();
        }

        return AttributeReadDescriptor::found(
            AttributeReadPlan::from_storage(
                AttributeReadPlanPath::ReceiverOwnProperty,
                AttributeReadPlanKind::ReceiverSlot, nullptr, location),
            read_storage_location(location));
    }

    AttributeWriteDescriptor
    Object::lookup_own_attribute_write_descriptor(TValue<String> name)
    {
        return lookup_existing_own_property_write_descriptor(this, name);
    }

    AttributeDeleteDescriptor
    Object::lookup_own_attribute_delete_descriptor(ThreadState *thread,
                                                   TValue<String> name)
    {
        return lookup_existing_own_property_delete_descriptor(thread, this,
                                                              name);
    }

    bool Object::add_own_property(ThreadState *thread, TValue<String> name,
                                  Value value)
    {
        value.assert_not_vm_sentinel();

        Shape *current_shape = get_shape();
        int32_t descriptor_idx = current_shape->lookup_descriptor_index(name);
        if(descriptor_idx >= 0)
        {
            return false;
        }
        if(!current_shape->allows_attribute_add_delete())
        {
            return false;
        }

        Shape *next_shape = current_shape->derive_transition(
            thread, name, ShapeTransitionVerb::Add,
            descriptor_flag(DescriptorFlag::None));
        set_shape(thread, next_shape);

        StorageLocation new_location =
            next_shape->resolve_present_property(name);
        assert(new_location.is_found());
        write_empty_storage_location(thread, new_location, value);
        return true;
    }

    bool Object::define_own_property(ThreadState *thread, TValue<String> name,
                                     Value value,
                                     DescriptorFlags descriptor_flags)
    {
        value.assert_not_vm_sentinel();

        Shape *current_shape = get_shape();
        int32_t descriptor_idx = current_shape->lookup_descriptor_index(name);
        if(descriptor_idx >= 0)
        {
            return false;
        }
        if(!current_shape->allows_attribute_add_delete())
        {
            return false;
        }

        Shape *next_shape = current_shape->derive_transition(
            thread, name, ShapeTransitionVerb::Add, descriptor_flags);
        set_shape(thread, next_shape);

        StorageLocation new_location =
            next_shape->resolve_present_property(name);
        assert(new_location.is_found());
        write_empty_storage_location(thread, new_location, value);
        return true;
    }

    Expected<bool> Object::set_existing_own_property(ThreadState *thread,
                                                     TValue<String> name,
                                                     Value value)
    {
        value.assert_not_vm_sentinel();

        AttributeWriteDescriptor descriptor =
            lookup_existing_own_property_write_descriptor(this, name);
        if(!descriptor.is_found())
        {
            return Expected<bool>::ok(false);
        }
        return store_attr_from_plan(thread, Value::from_oop(this),
                                    descriptor.plan, value);
    }

    Expected<bool> Object::set_own_property(ThreadState *thread,
                                            TValue<String> name, Value value)
    {
        value.assert_not_vm_sentinel();

        AttributeWriteDescriptor descriptor =
            lookup_own_attribute_write_descriptor(name);
        if(descriptor.is_found())
        {
            return store_attr_from_plan(thread, Value::from_oop(this),
                                        descriptor.plan, value);
        }
        if(descriptor.status == AttributeWriteStatus::NotFound)
        {
            return Expected<bool>::ok(add_own_property(thread, name, value));
        }
        return Expected<bool>::ok(false);
    }

    bool Object::delete_own_property(ThreadState *thread, TValue<String> name)
    {
        AttributeDeleteDescriptor descriptor =
            lookup_own_attribute_delete_descriptor(thread, name);
        if(!descriptor.is_found())
        {
            return false;
        }
        return delete_attr_from_plan(thread, Value::from_oop(this),
                                     descriptor.plan);
    }

    void Object::write_empty_storage_location(ThreadState *thread,
                                              StorageLocation location,
                                              Value value)
    {
        switch(location.kind)
        {
            case StorageKind::Inline:
                {
                    Value *slots = inline_slot_base();
                    uint32_t physical_idx =
                        static_cast<uint32_t>(location.physical_idx);
                    if(native_layout_id() == NativeLayoutId::Instance)
                    {
                        uint32_t initialized_slot_count = property_slot_count();
                        if(physical_idx >= initialized_slot_count)
                        {
                            assert(physical_idx < INT32_MAX);
                            for(uint32_t slot_idx = initialized_slot_count;
                                slot_idx < physical_idx; ++slot_idx)
                            {
                                slots[slot_idx] = Value::not_present();
                            }
                            set_property_slot_count(physical_idx + 1);
                        }
                        else
                        {
                            assert(slots[physical_idx].is_not_present());
                        }
                    }
                    else
                    {
                        assert(slots[physical_idx].is_not_present());
                    }
                    ensure_write_barrier<BarrierStrategy::ChildFirst>(
                        thread, this, value);
                    slots[physical_idx] = value;
                    return;
                }
            case StorageKind::Overflow:
                {
                    OverflowSlots *overflow_slots = get_overflow_slots();
                    assert(overflow_slots != nullptr);
                    assert(uint32_t(location.physical_idx) <
                           overflow_slots->get_size());
                    overflow_slots->set(thread, location.physical_idx, value);
                    return;
                }
        }
        __builtin_unreachable();
    }

    void Object::ensure_storage_for_shape(ThreadState *thread, Shape *new_shape)
    {
        if(new_shape == nullptr)
        {
            return;
        }

        int32_t overflow_slot_count =
            new_shape->get_next_slot_index() -
            int32_t(new_shape->get_inline_slot_capacity());
        if(overflow_slot_count <= 0)
        {
            return;
        }

        OverflowSlots *overflow_slots =
            ensure_overflow_slot(thread, overflow_slot_count - 1);
        if(overflow_slots->get_size() < uint32_t(overflow_slot_count))
        {
            overflow_slots->set_size(overflow_slot_count);
        }
    }

    OverflowSlots *Object::ensure_overflow_slot(ThreadState *thread,
                                                int32_t physical_idx)
    {
        assert(physical_idx >= 0);
        OverflowSlots *overflow_slots = get_overflow_slots();
        if(overflow_slots != nullptr &&
           uint32_t(physical_idx) < overflow_slots->get_capacity())
        {
            return overflow_slots;
        }

        uint32_t old_capacity =
            overflow_slots == nullptr ? 0 : overflow_slots->get_capacity();
        uint32_t new_capacity = std::max<uint32_t>(4, old_capacity);
        while(uint32_t(physical_idx) >= new_capacity)
        {
            new_capacity *= 2;
        }

        auto *new_overflow_slots = thread->make_internal_raw<OverflowSlots>(
            overflow_slots == nullptr ? 0 : overflow_slots->get_size(),
            new_capacity);
        if(overflow_slots != nullptr)
        {
            for(uint32_t slot_idx = 0;
                slot_idx < overflow_slots->get_capacity(); ++slot_idx)
            {
                new_overflow_slots->set(thread, slot_idx,
                                        overflow_slots->get(slot_idx));
            }
        }

        barrier_store<BarrierStrategy::OwnerOnly>(
            thread, this, &Object::overflow_storage, new_overflow_slots);
        return new_overflow_slots;
    }

}  // namespace cl
