#include "object_model/attr.h"
#include "object_model/property_storage.h"

#include "builtin_types/module_object.h"
#include "builtin_types/str.h"
#include "builtin_types/tuple.h"
#include "object_model/attribute_descriptor.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/slot_dict.h"
#include "runtime/fatal.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"

namespace cl
{
    static void invalidate_lookup_cells_for_class_target(Object *object)
    {
        Shape *shape = object->get_shape();
        if(shape != nullptr && shape->has_flag(ShapeFlag::IsClassObject))
        {
            native_cast<ClassObject>(object)
                ->invalidate_lookup_validity_cells();
        }
    }

    static AttributeReadPlanKind
    attribute_read_plan_kind_for_path(AttributeReadPlanPath path, Value value)
    {
        if(path == AttributeReadPlanPath::InstanceClassChain &&
           has_native_layout<Function>(value))
        {
            // Class-chain method plans load the defining class slot before
            // binding the function to the current receiver.
            return AttributeReadPlanKind::BindFunctionReceiver;
        }

        // Ordinary lookup hits are cached as storage loads, including hits
        // on the metaclass chain.
        return AttributeReadPlanKind::ReceiverSlot;
    }

    static AttributeReadDescriptor
    with_plan_kind(AttributeReadDescriptor descriptor,
                   AttributeReadPlanKind kind,
                   AttributeCacheBlocker blocker = AttributeCacheBlocker::None)
    {
        descriptor.plan.kind = kind;
        if(blocker != AttributeCacheBlocker::None)
        {
            descriptor.cache_blockers =
                attribute_cache_blockers(descriptor.cache_blockers, blocker);
        }
        return descriptor;
    }

    static AttributeReadDescriptor
    with_cache_blockers(AttributeReadDescriptor descriptor,
                        AttributeCacheBlockers blockers)
    {
        descriptor.cache_blockers |= blockers;
        return descriptor;
    }

    static AttributeReadDescriptor
    uncacheable_inline_receiver_descriptor(AttributeReadDescriptor descriptor)
    {
        descriptor.lookup_validity_cell = nullptr;
        descriptor.cache_blockers = attribute_cache_blockers(
            descriptor.cache_blockers, AttributeCacheBlocker::InlineReceiver);
        return descriptor;
    }

    static AttributeReadDescriptor
    shape_class_value_descriptor(ThreadState *thread, Value receiver)
    {
        Value class_value =
            Value::from_oop(thread->shape_of_value(receiver)->get_class());
        return AttributeReadDescriptor::found(
            AttributeReadPlan::constant(class_value), class_value);
    }

    static AttributeReadDescriptor special_read_descriptor(ThreadState *thread,
                                                           Value receiver,
                                                           DescriptorInfo info)
    {
        assert(info.has_flag(DescriptorFlag::SpecialRead));
        switch(info.special_kind())
        {
            case DescriptorSpecialKind::ShapeClass:
                return shape_class_value_descriptor(thread, receiver);
            case DescriptorSpecialKind::SlotDict:
                {
                    assert(receiver.is_ptr());
                    Object *object = receiver.get_ptr<Object>();
                    Value slotdict =
                        make_object_value<SlotDict>(object).raw_value();
                    return AttributeReadDescriptor::found(
                        AttributeReadPlan::constant(slotdict), slotdict,
                        attribute_cache_blocker(
                            AttributeCacheBlocker::UnsupportedDescriptorKind));
                }
            case DescriptorSpecialKind::ModuleBuiltins:
            case DescriptorSpecialKind::None:
                break;
        }
        __builtin_unreachable();
    }

    static bool can_change_class(const Object *object)
    {
        NativeLayoutId layout = object->native_layout_id();
        return !object->get_shape()->has_flag(ShapeFlag::IsImmutable) &&
               (layout == NativeLayoutId::Instance ||
                layout == NativeLayoutId::ModuleObject);
    }

    static bool descriptor_type_has_stable_protocol(ThreadState *thread,
                                                    ClassObject *type)
    {
        // The receiver's validity cell cannot see changes in the descriptor
        // MRO.
        return type->get_shape()->has_flag(ShapeFlag::IsImmutable) &&
               type->get_or_create_mro_shape_and_contents_validity_cell(thread)
                       ->dependency_mutability() ==
                   ValidityCellDependencyMutability::Immutable;
    }

    static AttributeCacheBlockers
    attribute_cache_blockers_for_class_value(ThreadState *thread, Value value)
    {
        // A change to the stored value's descriptor protocol need not write
        // the selected class slot or invalidate its lookup cell.
        if(value.is_ptr() && (can_change_class(value.get_ptr<Object>()) ||
                              !descriptor_type_has_stable_protocol(
                                  thread, thread->class_of_value(value))))
        {
            return attribute_cache_blocker(
                AttributeCacheBlocker::MutableDescriptorType);
        }
        return attribute_cache_blocker(AttributeCacheBlocker::None);
    }

    static Expected<bool> store_attr_change_class(ThreadState *thread,
                                                  Value receiver, Value value)
    {
        assert(receiver.is_ptr());
        Object *object = receiver.get_ptr<Object>();
        if(!can_change_class(object))
        {
            return Expected<bool>::raise_exception(
                thread, L"TypeError",
                L"__class__ assignment only supported for mutable types or "
                L"ModuleType subclasses");
        }
        if(!has_native_layout<ClassObject>(value))
        {
            return Expected<bool>::raise_exception(
                thread, L"TypeError",
                L"__class__ assignment requires a class object");
        }
        TValue<ClassObject> new_class =
            TValue<ClassObject>::from_value_assumed(value);
        if(new_class.extract()->instance_native_layout_id() !=
           object->native_layout_id())
        {
            return Expected<bool>::raise_exception(
                thread, L"TypeError",
                L"__class__ assignment only supported for mutable types or "
                L"ModuleType subclasses");
        }

        object->set_shape(thread,
                          object->get_shape()->clone_with_class(new_class));
        return Expected<bool>::ok(true);
    }

    static Value
    class_chain_shape_class_receiver(const ClassObject *class_object,
                                     AttributeReadPlanPath path,
                                     AttributeBindingContext binding)
    {
        if(path == AttributeReadPlanPath::ClassObjectChain)
        {
            return Value::from_oop(const_cast<ClassObject *>(class_object));
        }
        return binding.self;
    }

    static AttributeReadDescriptor
    lookup_inline_shape_attribute_read_descriptor(ThreadState *thread,
                                                  Value receiver,
                                                  TValue<String> name)
    {
        DescriptorLookup lookup =
            thread->shape_of_value(receiver)
                ->lookup_descriptor_including_latent(name);
        if(!lookup.is_present())
        {
            return AttributeReadDescriptor::not_found();
        }
        if(lookup.info.has_flag(DescriptorFlag::SpecialRead))
        {
            return special_read_descriptor(thread, receiver, lookup.info);
        }
        return AttributeReadDescriptor::not_found();
    }

    static AttributeCacheBlockers
    superseded_class_read_descriptor_cache_blockers(
        ThreadState *thread, const AttributeReadDescriptor &descriptor)
    {
        if(!descriptor.is_found())
        {
            return attribute_cache_blocker(AttributeCacheBlocker::None);
        }

        return descriptor.cache_blockers |
               attribute_cache_blockers_for_class_value(
                   thread, descriptor.lookup_value);
    }

    static AttributeReadDescriptor
    with_mro_shape_and_contents_validity_cell_if_unblocked(
        ThreadState *thread, AttributeReadDescriptor descriptor,
        ClassObject *cls)
    {
        descriptor.lookup_validity_cell = nullptr;
        if(descriptor.is_found() &&
           attribute_cache_blockers_are_none(descriptor.cache_blockers) &&
           !descriptor.plan.is_descriptor_get())
        {
            descriptor.lookup_validity_cell =
                cls->get_or_create_mro_shape_and_contents_validity_cell(thread);
        }
        return descriptor;
    }

    static AttributeReadDescriptor
    with_mro_and_metaclass_mro_shape_and_contents_validity_cell_if_unblocked(
        ThreadState *thread, AttributeReadDescriptor descriptor,
        ClassObject *cls)
    {
        descriptor.lookup_validity_cell = nullptr;
        if(descriptor.is_found() &&
           attribute_cache_blockers_are_none(descriptor.cache_blockers) &&
           !descriptor.plan.is_descriptor_get())
        {
            descriptor.lookup_validity_cell =
                cls->get_or_create_mro_and_metaclass_mro_shape_and_contents_validity_cell(
                    thread);
        }
        return descriptor;
    }

    static AttributeWriteDescriptor
    with_mro_shape_and_contents_validity_cell_if_unblocked(
        ThreadState *thread, AttributeWriteDescriptor descriptor,
        ClassObject *cls)
    {
        descriptor.lookup_validity_cell = nullptr;
        if(descriptor.is_found() &&
           attribute_cache_blockers_are_none(descriptor.cache_blockers))
        {
            descriptor.lookup_validity_cell =
                cls->get_or_create_mro_shape_and_contents_validity_cell(thread);
        }
        return descriptor;
    }

    static AttributeDeleteDescriptor
    with_mro_shape_and_contents_validity_cell_if_unblocked(
        ThreadState *thread, AttributeDeleteDescriptor descriptor,
        ClassObject *cls)
    {
        descriptor.lookup_validity_cell = nullptr;
        if(descriptor.is_found() &&
           attribute_cache_blockers_are_none(descriptor.cache_blockers))
        {
            descriptor.lookup_validity_cell =
                cls->get_or_create_mro_shape_and_contents_validity_cell(thread);
        }
        return descriptor;
    }

    static AttributeReadDescriptor class_chain_read_descriptor_from_lookup(
        ThreadState *thread, const ClassObject *class_object,
        ClassObject *storage_class, DescriptorLookup lookup,
        AttributeReadPlanPath path, AttributeBindingContext binding)
    {
        if(lookup.info.has_flag(DescriptorFlag::SpecialRead))
        {
            return special_read_descriptor(
                thread,
                class_chain_shape_class_receiver(class_object, path, binding),
                lookup.info);
        }

        Value value =
            storage_class->read_storage_location(lookup.storage_location());
        return AttributeReadDescriptor::found(
            AttributeReadPlan::from_storage(
                path, attribute_read_plan_kind_for_path(path, value),
                storage_class, lookup.storage_location()),
            value);
    }

    static AttributeReadDescriptor lookup_class_chain_read_descriptor(
        ThreadState *thread, const ClassObject *class_object,
        TValue<String> name, AttributeReadPlanPath path,
        AttributeBindingContext binding)
    {
        Value mro_value = class_object->get_mro_value();
        assert(has_native_layout<Tuple>(mro_value));
        Tuple *mro = native_cast<Tuple>(mro_value);
        for(uint32_t mro_idx = 0; mro_idx < mro->size(); ++mro_idx)
        {
            Value class_value = mro->item_unchecked(mro_idx);
            ClassObject *cls = try_native_cast<ClassObject>(class_value);
            if(cls == nullptr)
            {
                continue;
            }

            DescriptorLookup lookup =
                cls->get_shape()->lookup_present_descriptor(name);
            if(!lookup.is_present())
            {
                continue;
            }
            return class_chain_read_descriptor_from_lookup(
                thread, class_object, cls, lookup, path, binding);
        }

        return AttributeReadDescriptor::not_found();
    }

    static bool find_class_in_mro(Tuple *mro, ClassObject *target_class,
                                  uint32_t &index)
    {
        for(uint32_t mro_idx = 0; mro_idx < mro->size(); ++mro_idx)
        {
            if(mro->item_unchecked(mro_idx) == Value::from_oop(target_class))
            {
                index = mro_idx;
                return true;
            }
        }
        return false;
    }

    static AttributeReadDescriptor
    lookup_class_chain_read_descriptor_until_mro_index(
        ThreadState *thread, const ClassObject *class_object, Tuple *mro,
        uint32_t stop_mro_idx, TValue<String> name, AttributeReadPlanPath path,
        AttributeBindingContext binding)
    {
        assert(stop_mro_idx <= mro->size());
        for(uint32_t mro_idx = 0; mro_idx < stop_mro_idx; ++mro_idx)
        {
            Value class_value = mro->item_unchecked(mro_idx);
            ClassObject *cls = try_native_cast<ClassObject>(class_value);
            if(cls == nullptr)
            {
                continue;
            }

            DescriptorLookup lookup =
                cls->get_shape()->lookup_present_descriptor(name);
            if(!lookup.is_present())
            {
                continue;
            }
            return class_chain_read_descriptor_from_lookup(
                thread, class_object, cls, lookup, path, binding);
        }

        return AttributeReadDescriptor::not_found();
    }

    static AttributeReadDescriptor lookup_instance_attribute_read_descriptor(
        ThreadState *thread, const ClassObject *class_object,
        TValue<String> name, Value receiver)
    {
        return lookup_class_chain_read_descriptor(
            thread, class_object, name,
            AttributeReadPlanPath::InstanceClassChain,
            AttributeBindingContext{receiver, class_object});
    }

    static AttributeReadDescriptor
    lookup_class_attribute_read_descriptor(ThreadState *thread,
                                           const ClassObject *class_object,
                                           TValue<String> name)
    {
        return lookup_class_chain_read_descriptor(
            thread, class_object, name, AttributeReadPlanPath::ClassObjectChain,
            AttributeBindingContext{Value::None(), class_object});
    }

    static AttributeReadDescriptor lookup_metaclass_attribute_read_descriptor(
        ThreadState *thread, const ClassObject *metaclass, TValue<String> name,
        ClassObject *receiver_class)
    {
        return lookup_class_chain_read_descriptor(
            thread, metaclass, name, AttributeReadPlanPath::MetaclassChain,
            AttributeBindingContext{Value::from_oop(receiver_class),
                                    metaclass});
    }

    static Value lookup_descriptor_hook(ThreadState *thread, ClassObject *type,
                                        DunderName name)
    {
        return lookup_class_attribute_read_descriptor(thread, type,
                                                      thread->dunder_name(name))
            .lookup_value;
    }

    DescriptorProtocol DescriptorProtocol::classify(ThreadState *thread,
                                                    ClassObject *type)
    {
        uint8_t flags = 0;
        if(!lookup_descriptor_hook(thread, type, DunderName::Get)
                .is_not_present())
        {
            flags |= HasGet;
        }
        if(!lookup_descriptor_hook(thread, type, DunderName::Set)
                .is_not_present() ||
           !lookup_descriptor_hook(thread, type, DunderName::Delete)
                .is_not_present())
        {
            flags |= HasSetOrDelete;
        }
        return DescriptorProtocol(flags);
    }

    enum class DescriptorReadClassification : uint8_t
    {
        General,
        InstanceAttribute,
    };

    static bool needs_class_read_descriptor_classification(
        const AttributeReadDescriptor &descriptor)
    {
        if(!descriptor.is_found() ||
           descriptor.plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
        {
            return false;
        }

        // The function getter returns the function unchanged on class reads.
        return descriptor.plan.path !=
                   AttributeReadPlanPath::ClassObjectChain ||
               !has_native_layout<Function>(descriptor.lookup_value);
    }

    NOINLINE static AttributeReadDescriptor
    classify_found_class_read_descriptor(
        ThreadState *thread, AttributeReadDescriptor descriptor,
        DescriptorReadClassification classification)
    {
        ClassObject *type = thread->class_of_value(descriptor.lookup_value);
        DescriptorProtocol protocol =
            type->get_or_create_descriptor_protocol(thread);
        if(!protocol.has_get())
        {
            return descriptor;
        }

        AttributeReadPlanKind kind =
            protocol.is_data_descriptor()
                ? AttributeReadPlanKind::DataDescriptorGet
                : AttributeReadPlanKind::NonDataDescriptorGet;
        if(classification == DescriptorReadClassification::InstanceAttribute &&
           kind == AttributeReadPlanKind::DataDescriptorGet &&
           type == thread->class_for_native_layout(NativeLayoutId::Property))
        {
            kind = AttributeReadPlanKind::ExactPropertyGet;
        }
        else if(type ==
                thread->class_for_native_layout(NativeLayoutId::StaticMethod))
        {
            kind = AttributeReadPlanKind::StaticMethodGet;
        }
        descriptor = with_plan_kind(
            descriptor, kind, AttributeCacheBlocker::UnsupportedDescriptorKind);
        Value getter = lookup_descriptor_hook(thread, type, DunderName::Get);
        if(has_native_layout<Function>(getter))
        {
            descriptor.plan.constant_or_getter = getter;
        }
        else
        {
            descriptor.generic_getter = getter;
        }
        return descriptor;
    }

    // Keep the early return in the resolver so a missing class descriptor
    // does not add a call to an own-slot read.
    static ALWAYSINLINE AttributeReadDescriptor classify_class_read_descriptor(
        ThreadState *thread, AttributeReadDescriptor descriptor,
        DescriptorReadClassification classification =
            DescriptorReadClassification::General)
    {
        if(!needs_class_read_descriptor_classification(descriptor))
        {
            return descriptor;
        }
        return classify_found_class_read_descriptor(thread, descriptor,
                                                    classification);
    }

    static AttributeReadDescriptor
    finalize_instance_class_read(ThreadState *thread,
                                 AttributeReadDescriptor descriptor,
                                 ClassObject *receiver_class)
    {
        if(descriptor.cache_blockers !=
               attribute_cache_blocker(
                   AttributeCacheBlocker::UnsupportedDescriptorKind) ||
           !descriptor.plan.is_descriptor_get() ||
           descriptor.plan.constant_or_getter.is_not_present())
        {
            return with_mro_shape_and_contents_validity_cell_if_unblocked(
                thread, descriptor, receiver_class);
        }

        Value value = descriptor.lookup_value;
        if((value.is_ptr() && can_change_class(value.get_ptr<Object>())) ||
           !descriptor_type_has_stable_protocol(thread,
                                                thread->class_of_value(value)))
        {
            return descriptor;
        }

        descriptor.cache_blockers =
            attribute_cache_blocker(AttributeCacheBlocker::None);
        descriptor.lookup_validity_cell =
            receiver_class->get_or_create_mro_shape_and_contents_validity_cell(
                thread);
        return descriptor;
    }

    static AttributeCacheBlockers mutation_cache_blockers_for_class_value(
        ThreadState *thread, const AttributeReadDescriptor &descriptor,
        ClassObject *type)
    {
        Value value = descriptor.lookup_value;
        if((value.is_ptr() && can_change_class(value.get_ptr<Object>())) ||
           !descriptor_type_has_stable_protocol(thread, type))
        {
            return attribute_cache_blockers(
                descriptor.cache_blockers,
                AttributeCacheBlocker::MutableDescriptorType);
        }
        return descriptor.cache_blockers;
    }

    static AttributeReadDescriptor
    guard_plain_class_slot(ThreadState *thread,
                           AttributeReadDescriptor descriptor)
    {
        if(descriptor.is_found() &&
           descriptor.plan.kind == AttributeReadPlanKind::ReceiverSlot)
        {
            descriptor.cache_blockers |=
                attribute_cache_blockers_for_class_value(
                    thread, descriptor.lookup_value);
        }
        return descriptor;
    }

    static AttributeReadDescriptor
    resolve_class_attr_read_descriptor(ThreadState *thread, ClassObject *cls,
                                       TValue<String> name)
    {
        AttributeReadDescriptor class_descriptor =
            classify_class_read_descriptor(
                thread,
                lookup_class_attribute_read_descriptor(thread, cls, name));
        if(class_descriptor.is_found())
        {
            return with_mro_and_metaclass_mro_shape_and_contents_validity_cell_if_unblocked(
                thread, guard_plain_class_slot(thread, class_descriptor), cls);
        }

        ClassObject *metaclass = cls->get_shape()->get_class();
        if(metaclass == cls)
        {
            return AttributeReadDescriptor::not_found();
        }

        AttributeReadDescriptor metaclass_descriptor =
            classify_class_read_descriptor(
                thread, lookup_metaclass_attribute_read_descriptor(
                            thread, metaclass, name, cls));
        return with_mro_and_metaclass_mro_shape_and_contents_validity_cell_if_unblocked(
            thread, guard_plain_class_slot(thread, metaclass_descriptor), cls);
    }

    AttributeReadDescriptor resolve_attr_read_descriptor(ThreadState *thread,
                                                         Value obj,
                                                         TValue<String> name)
    {
        if(likely(obj.is_ptr()))
        {
            Object *object = obj.get_ptr<Object>();
            if(object->get_shape()->has_flag(ShapeFlag::IsClassObject))
            {
                assert(object->native_layout_id() ==
                       NativeLayoutId::ClassObject);
                return resolve_class_attr_read_descriptor(
                    thread, static_cast<ClassObject *>(object), name);
            }

            ClassObject *class_object = object->get_shape()->get_class();
            AttributeReadDescriptor class_descriptor =
                classify_class_read_descriptor(
                    thread,
                    lookup_instance_attribute_read_descriptor(
                        thread, class_object, name, obj),
                    DescriptorReadClassification::InstanceAttribute);
            if(class_descriptor.is_found() &&
               class_descriptor.plan.is_data_descriptor_get())
            {
                return finalize_instance_class_read(thread, class_descriptor,
                                                    class_object);
            }

            DescriptorLookup own_lookup =
                object->get_shape()->lookup_descriptor_including_latent(name);
            if(own_lookup.is_present() &&
               own_lookup.info.has_flag(DescriptorFlag::SpecialRead))
            {
                return with_mro_shape_and_contents_validity_cell_if_unblocked(
                    thread,
                    with_cache_blockers(
                        special_read_descriptor(thread, obj, own_lookup.info),
                        superseded_class_read_descriptor_cache_blockers(
                            thread, class_descriptor)),
                    class_object);
            }

            AttributeReadDescriptor own_descriptor =
                object->lookup_own_attribute_descriptor(name);
            if(own_descriptor.is_found())
            {
                return with_mro_shape_and_contents_validity_cell_if_unblocked(
                    thread,
                    with_cache_blockers(
                        own_descriptor,
                        superseded_class_read_descriptor_cache_blockers(
                            thread, class_descriptor)),
                    class_object);
            }

            // Replacing the class slot value can change how the read binds.
            return finalize_instance_class_read(
                thread, guard_plain_class_slot(thread, class_descriptor),
                class_object);
        }

        AttributeReadDescriptor inline_shape_descriptor =
            lookup_inline_shape_attribute_read_descriptor(thread, obj, name);
        if(inline_shape_descriptor.is_found())
        {
            return uncacheable_inline_receiver_descriptor(
                inline_shape_descriptor);
        }

        ClassObject *class_object = thread->class_of_value(obj);
        return uncacheable_inline_receiver_descriptor(
            classify_class_read_descriptor(
                thread, lookup_instance_attribute_read_descriptor(
                            thread, class_object, name, obj)));
    }

    AttributeReadDescriptor
    resolve_attr_value_read_descriptor(ThreadState *thread, Value obj,
                                       TValue<String> name)
    {
        AttributeReadDescriptor descriptor =
            resolve_attr_read_descriptor(thread, obj, name);
        if(descriptor.plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
        {
            ClassObject *function_class =
                thread->class_for_native_layout(NativeLayoutId::Function);
            descriptor.plan.constant_or_getter =
                function_class->get_own_property(
                    thread->dunder_name(DunderName::Get));
            assert(has_native_layout<Function>(
                descriptor.plan.constant_or_getter));
        }
        else if(descriptor.plan.path == AttributeReadPlanPath::MetaclassChain &&
                descriptor.plan.is_descriptor_get() &&
                has_native_layout<Function>(descriptor.lookup_value))
        {
            // The metaclass lookup already supplied the function getter.
            descriptor.plan.kind = AttributeReadPlanKind::BindFunctionReceiver;
        }
        return descriptor;
    }

    AttributeReadDescriptor
    resolve_special_method_read_descriptor(ThreadState *thread, Value obj,
                                           TValue<String> name)
    {
        ClassObject *class_object = thread->class_of_value(obj);
        AttributeReadDescriptor descriptor = classify_class_read_descriptor(
            thread, lookup_instance_attribute_read_descriptor(
                        thread, class_object, name, obj));
        if(!obj.is_ptr())
        {
            return uncacheable_inline_receiver_descriptor(descriptor);
        }
        return with_mro_shape_and_contents_validity_cell_if_unblocked(
            thread, descriptor, class_object);
    }

    bool is_callable(ThreadState *thread, Value obj)
    {
        if(has_native_layout<Function>(obj) ||
           has_native_layout<ClassObject>(obj))
        {
            return true;
        }
        return resolve_special_method_read_descriptor(
                   thread, obj, thread->dunder_name(DunderName::Call))
            .is_found();
    }

    AttributeReadDescriptor
    resolve_reflected_priority_special_method_read_descriptor(
        ThreadState *thread, Value receiver, Value alternate,
        TValue<String> name)
    {
        ClassObject *receiver_class = thread->class_of_value(receiver);
        ClassObject *alternate_class = thread->class_of_value(alternate);
        if(receiver_class == alternate_class)
        {
            return AttributeReadDescriptor::not_found();
        }

        Value mro_value = receiver_class->get_mro_value();
        assert(has_native_layout<Tuple>(mro_value));
        Tuple *mro = native_cast<Tuple>(mro_value);
        uint32_t alternate_mro_idx = 0;
        if(!find_class_in_mro(mro, alternate_class, alternate_mro_idx))
        {
            return AttributeReadDescriptor::not_found();
        }

        AttributeReadDescriptor descriptor = classify_class_read_descriptor(
            thread, lookup_class_chain_read_descriptor_until_mro_index(
                        thread, receiver_class, mro, alternate_mro_idx, name,
                        AttributeReadPlanPath::InstanceClassChain,
                        AttributeBindingContext{receiver, receiver_class}));
        if(!receiver.is_ptr())
        {
            return uncacheable_inline_receiver_descriptor(descriptor);
        }
        return with_mro_shape_and_contents_validity_cell_if_unblocked(
            thread, descriptor, receiver_class);
    }

    DescriptorGetCall
    prepare_descriptor_get_call(ThreadState *thread, Value receiver,
                                const AttributeReadDescriptor &read)
    {
        assert(read.plan.needs_getter_for_value_read());
        Value getter = read.generic_getter.is_not_present()
                           ? read.plan.constant_or_getter
                           : read.generic_getter;
        assert(!getter.is_not_present());
        switch(read.plan.path)
        {
            case AttributeReadPlanPath::InstanceClassChain:
            case AttributeReadPlanPath::MetaclassChain:
                return {getter, read.lookup_value, receiver,
                        Value::from_oop(thread->class_of_value(receiver))};
            case AttributeReadPlanPath::ClassObjectChain:
                return {getter, read.lookup_value, Value::None(), receiver};
            case AttributeReadPlanPath::ReceiverOwnProperty:
                assert(false && "own slot cannot require descriptor dispatch");
                __builtin_unreachable();
        }
        __builtin_unreachable();
    }

    Value load_attr_from_plan(Value receiver, const AttributeReadPlan &plan)
    {
        if(plan.kind == AttributeReadPlanKind::ConstantValue)
        {
            return plan.constant_or_getter;
        }

        const Object *storage_owner = plan.storage_owner;
        if(storage_owner == nullptr)
        {
            assert(receiver.is_ptr());
            storage_owner = receiver.get_ptr<Object>();
        }
        if(plan.kind == AttributeReadPlanKind::ReceiverSlot ||
           plan.kind == AttributeReadPlanKind::BindFunctionReceiver)
        {
            return storage_owner->read_storage_location(plan.storage_location);
        }

        if(plan.is_descriptor_get())
        {
            fatal("descriptor __get__ requires interpreter dispatch");
        }

        __builtin_unreachable();
    }

    bool load_method_from_plan(Value receiver, const AttributeReadPlan &plan,
                               Value &callable_out, Value &self_out)
    {
        callable_out = load_attr_from_plan(receiver, plan);
        if(plan.kind == AttributeReadPlanKind::ConstantValue)
        {
            self_out = Value::not_present();
            return true;
        }
        if(plan.kind == AttributeReadPlanKind::BindFunctionReceiver &&
           has_native_layout<Function>(callable_out))
        {
            self_out = receiver;
        }
        else
        {
            self_out = Value::not_present();
        }
        return true;
    }

    bool load_method(ThreadState *thread, Value obj, TValue<String> name,
                     Value &callable_out, Value &self_out)
    {
        AttributeReadDescriptor descriptor =
            resolve_attr_read_descriptor(thread, obj, name);
        if(!descriptor.is_found())
        {
            callable_out = Value::not_present();
            self_out = Value::not_present();
            return false;
        }
        return load_method_from_plan(obj, descriptor.plan, callable_out,
                                     self_out);
    }

    Value load_attr(ThreadState *thread, Value obj, TValue<String> name)
    {
        AttributeReadDescriptor descriptor =
            resolve_attr_read_descriptor(thread, obj, name);
        if(!descriptor.is_found())
        {
            return Value::not_present();
        }
        return load_attr_from_plan(obj, descriptor.plan);
    }

    AttributeWriteDescriptor resolve_attr_write_descriptor(ThreadState *thread,
                                                           Value obj,
                                                           TValue<String> name)
    {
        if(!obj.is_ptr())
        {
            return AttributeWriteDescriptor::non_object_receiver();
        }

        Object *object = obj.get_ptr<Object>();
        ClassObject *lookup_class = object->get_shape()->get_class();
        AttributeReadDescriptor class_descriptor =
            lookup_class_attribute_read_descriptor(thread, lookup_class, name);
        AttributeCacheBlockers cache_blockers = class_descriptor.cache_blockers;
        if(class_descriptor.is_found())
        {
            Value value = class_descriptor.lookup_value;
            ClassObject *type = thread->class_of_value(value);
            DescriptorProtocol protocol =
                type->get_or_create_descriptor_protocol(thread);
            if(protocol.is_data_descriptor())
            {
                Value set_hook =
                    lookup_descriptor_hook(thread, type, DunderName::Set);
                if(set_hook.is_not_present())
                {
                    return AttributeWriteDescriptor::disallowed();
                }
                AttributeWriteDescriptor setter =
                    AttributeWriteDescriptor::found(
                        AttributeMutationPlan::descriptor_mutation(
                            AttributeMutationPlanKind::DescriptorSet, value,
                            set_hook));
                if(object->get_shape()->has_flag(ShapeFlag::IsClassObject) ||
                   !has_native_layout<Function>(set_hook))
                {
                    return setter;
                }
                setter.cache_blockers = mutation_cache_blockers_for_class_value(
                    thread, class_descriptor, type);
                if(attribute_cache_blockers_are_none(setter.cache_blockers) &&
                   type == thread->class_for_native_layout(
                               NativeLayoutId::Property))
                {
                    setter.plan.kind =
                        AttributeMutationPlanKind::ExactPropertySet;
                }
                return with_mro_shape_and_contents_validity_cell_if_unblocked(
                    thread, setter, lookup_class);
            }
            cache_blockers = mutation_cache_blockers_for_class_value(
                thread, class_descriptor, type);
        }

        AttributeWriteDescriptor own_descriptor =
            object->lookup_own_attribute_write_descriptor(name);
        own_descriptor.cache_blockers |= cache_blockers;
        if(!own_descriptor.is_found())
        {
            if(string_eq(name, thread->dunder_name(DunderName::Class)))
            {
                return AttributeWriteDescriptor::found(
                    AttributeMutationPlan::change_class());
            }
            return own_descriptor;
        }

        return with_mro_shape_and_contents_validity_cell_if_unblocked(
            thread, own_descriptor, lookup_class);
    }

    AttributeDeleteDescriptor
    resolve_attr_delete_descriptor(ThreadState *thread, Value obj,
                                   TValue<String> name)
    {
        if(!obj.is_ptr())
        {
            return AttributeDeleteDescriptor::non_object_receiver();
        }

        Object *object = obj.get_ptr<Object>();
        ClassObject *lookup_class = object->get_shape()->get_class();
        AttributeReadDescriptor class_descriptor =
            lookup_class_attribute_read_descriptor(thread, lookup_class, name);
        AttributeCacheBlockers cache_blockers = class_descriptor.cache_blockers;
        if(class_descriptor.is_found())
        {
            Value value = class_descriptor.lookup_value;
            ClassObject *type = thread->class_of_value(value);
            DescriptorProtocol protocol =
                type->get_or_create_descriptor_protocol(thread);
            if(protocol.is_data_descriptor())
            {
                Value delete_hook =
                    lookup_descriptor_hook(thread, type, DunderName::Delete);
                if(delete_hook.is_not_present())
                {
                    return AttributeDeleteDescriptor::disallowed();
                }
                AttributeDeleteDescriptor deleter =
                    AttributeDeleteDescriptor::found(
                        AttributeMutationPlan::descriptor_mutation(
                            AttributeMutationPlanKind::DescriptorDelete, value,
                            delete_hook));
                if(object->get_shape()->has_flag(ShapeFlag::IsClassObject) ||
                   !has_native_layout<Function>(delete_hook))
                {
                    return deleter;
                }
                deleter.cache_blockers =
                    mutation_cache_blockers_for_class_value(
                        thread, class_descriptor, type);
                return with_mro_shape_and_contents_validity_cell_if_unblocked(
                    thread, deleter, lookup_class);
            }
            cache_blockers = mutation_cache_blockers_for_class_value(
                thread, class_descriptor, type);
        }

        AttributeDeleteDescriptor own_descriptor =
            object->lookup_own_attribute_delete_descriptor(thread, name);
        if(!own_descriptor.is_found())
        {
            return own_descriptor;
        }

        own_descriptor.cache_blockers |= cache_blockers;
        return with_mro_shape_and_contents_validity_cell_if_unblocked(
            thread, own_descriptor, lookup_class);
    }

    Expected<bool> store_attr_from_plan(ThreadState *thread, Value receiver,
                                        const AttributeMutationPlan &plan,
                                        Value value)
    {
        value.assert_not_vm_sentinel();

        if(unlikely(plan.is_change_class()))
        {
            return store_attr_change_class(thread, receiver, value);
        }
        assert(!plan.is_descriptor_set());
        if(likely(!plan.is_add_own_property()))
        {
            Object *storage_owner = plan.storage_owner;
            if(storage_owner == nullptr)
            {
                assert(receiver.is_ptr());
                storage_owner = receiver.get_ptr<Object>();
            }

            storage_owner->write_storage_location(
                thread, plan.storage_location(), value);
            invalidate_lookup_cells_for_class_target(storage_owner);
            return Expected<bool>::ok(true);
        }

        assert(plan.is_add_own_property());
        assert(receiver.is_ptr());
        assert(plan.next_shape != nullptr);
        assert(plan.storage_kind == StorageKind::Inline);
        Object *object = receiver.get_ptr<Object>();
        object->set_shape(thread, plan.next_shape);
        object->write_empty_storage_location(thread, plan.storage_location(),
                                             value);
        return Expected<bool>::ok(true);
    }

    bool delete_attr_from_plan(ThreadState *thread, Value receiver,
                               const AttributeMutationPlan &plan)
    {
        assert(plan.is_delete_own_property());
        assert(receiver.is_ptr());
        assert(plan.next_shape != nullptr);
        Object *object = receiver.get_ptr<Object>();
        object->set_shape(thread, plan.next_shape);
        object->write_storage_location(thread, plan.storage_location(),
                                       Value::not_present());
        return true;
    }

    // Attribute mapping entries are the stored own namespace entries that back
    // live mapping views like globals() and, later, obj.__dict__. They are
    // deliberately narrower than attribute lookup: special-read descriptors,
    // synthetic shape values, and inherited/class-chain results do not appear
    // here.
    bool descriptor_is_attribute_mapping_entry(DescriptorInfo info)
    {
        return info.storage_location().is_found() &&
               !info.has_flag(DescriptorFlag::SpecialRead);
    }

    bool own_attribute_mapping_entry_at(Object *object, uint32_t descriptor_idx,
                                        AttributeMappingEntry &entry)
    {
        assert(object != nullptr);
        Shape *shape = object->get_shape();
        assert(shape != nullptr);
        if(descriptor_idx >= shape->present_count())
        {
            return false;
        }

        DescriptorInfo info = shape->get_descriptor_info(descriptor_idx);
        if(!descriptor_is_attribute_mapping_entry(info))
        {
            return false;
        }

        Value value = object->read_storage_location(info.storage_location());
        if(value.is_not_present())
        {
            return false;
        }

        entry = AttributeMappingEntry{
            shape->get_property_name(descriptor_idx).raw_value(), value};
        return true;
    }

    Value load_own_attribute_mapping_entry(ThreadState *thread, Object *object,
                                           TValue<String> name)
    {
        assert(object != nullptr);
        Shape *shape = object->get_shape();
        assert(shape != nullptr);
        int32_t descriptor_idx = shape->lookup_descriptor_index(name);
        if(descriptor_idx < 0)
        {
            return thread->set_pending_builtin_exception_none(L"KeyError");
        }

        AttributeMappingEntry entry;
        if(!own_attribute_mapping_entry_at(
               object, static_cast<uint32_t>(descriptor_idx), entry))
        {
            return thread->set_pending_builtin_exception_none(L"KeyError");
        }
        return entry.value;
    }

    size_t count_own_attribute_mapping_entries(Object *object)
    {
        assert(object != nullptr);
        Shape *shape = object->get_shape();
        assert(shape != nullptr);
        size_t count = 0;
        AttributeMappingEntry entry;
        for(uint32_t idx = 0; idx < shape->present_count(); ++idx)
        {
            if(own_attribute_mapping_entry_at(object, idx, entry))
            {
                ++count;
            }
        }
        return count;
    }

    Expected<bool> store_attr(ThreadState *thread, Value obj,
                              TValue<String> name, Value value)
    {
        value.assert_not_vm_sentinel();

        AttributeWriteDescriptor descriptor =
            resolve_attr_write_descriptor(thread, obj, name);
        if(descriptor.is_found())
        {
            if(descriptor.plan.is_descriptor_set())
            {
                CL_TRY(execute_descriptor_mutation(*thread, descriptor.plan,
                                                   obj, value));
                return Expected<bool>::ok(true);
            }
            return store_attr_from_plan(thread, obj, descriptor.plan, value);
        }
        if(descriptor.status == AttributeWriteStatus::NotFound && obj.is_ptr())
        {
            return Expected<bool>::ok(
                obj.get_ptr<Object>()->add_own_property(thread, name, value));
        }
        return Expected<bool>::ok(false);
    }

    Expected<bool> delete_attr(ThreadState *thread, Value obj,
                               TValue<String> name)
    {
        AttributeDeleteDescriptor descriptor =
            resolve_attr_delete_descriptor(thread, obj, name);
        if(descriptor.is_found())
        {
            if(descriptor.plan.is_descriptor_delete())
            {
                CL_TRY(execute_descriptor_mutation(*thread, descriptor.plan,
                                                   obj, Value::None()));
                return Expected<bool>::ok(true);
            }
            return Expected<bool>::ok(
                delete_attr_from_plan(thread, obj, descriptor.plan));
        }
        return Expected<bool>::ok(false);
    }
}  // namespace cl
