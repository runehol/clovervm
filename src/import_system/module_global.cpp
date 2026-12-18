#include "import_system/module_global.h"
#include "builtin_types/module_object.h"
#include "object_model/property_storage.h"
#include "object_model/shape.h"
#include "object_model/shape_descriptor.h"
#include "runtime/thread_state.h"

namespace cl
{
    ModuleGlobalReadDescriptor resolve_module_global_read_descriptor(
        ThreadState *thread, ModuleObject *module, TValue<String> name)
    {
        assert(module != nullptr);

        StorageLocation module_location =
            module->get_shape()->resolve_present_property(name);
        if(module_location.is_found())
        {
            ValidityCell *cell =
                module->get_or_create_module_globals_validity_cell(thread);
            return ModuleGlobalReadDescriptor::found(
                ModuleGlobalReadPlan::slot(module, module_location),
                module->read_storage_location(module_location), cell);
        }

        ModuleBuiltinsLookup builtins_lookup =
            module->get_module_builtins_lookup(thread);
        if(!builtins_lookup.is_module())
        {
            return ModuleGlobalReadDescriptor::uncacheable_builtins_object(
                builtins_lookup.builtins_object);
        }

        ModuleObject *builtins_module = builtins_lookup.builtins_module;
        ValidityCell *cell = builtins_lookup.lookup_validity_cell;

        StorageLocation builtins_location =
            builtins_module->get_shape()->resolve_present_property(name);
        if(!builtins_location.is_found())
        {
            return ModuleGlobalReadDescriptor::not_found();
        }

        return ModuleGlobalReadDescriptor::found(
            ModuleGlobalReadPlan::slot(builtins_module, builtins_location),
            builtins_module->read_storage_location(builtins_location), cell);
    }

    ModuleGlobalWriteDescriptor resolve_module_global_write_descriptor(
        ThreadState *thread, ModuleObject *module, TValue<String> name)
    {
        assert(module != nullptr);
        Shape *shape = module->get_shape();
        if(!shape->allows_attribute_updates())
        {
            return ModuleGlobalWriteDescriptor::disallowed();
        }

        DescriptorLookup descriptor =
            shape->lookup_descriptor_including_latent(name);
        if(descriptor.is_present())
        {
            if(descriptor.info.has_flag(DescriptorFlag::SpecialMutate))
            {
                switch(descriptor.info.special_kind())
                {
                    case DescriptorSpecialKind::ModuleBuiltins:
                        module
                            ->invalidate_module_builtins_binding_validity_cell();
                        return ModuleGlobalWriteDescriptor::found(
                            ModuleGlobalMutationPlan::store_existing(
                                module, descriptor.info.storage_location()));
                    case DescriptorSpecialKind::ShapeClass:
                    case DescriptorSpecialKind::SlotDict:
                        return ModuleGlobalWriteDescriptor::read_only();
                    case DescriptorSpecialKind::None:
                        break;
                }
                __builtin_unreachable();
            }
            if(descriptor.info.has_flag(DescriptorFlag::ReadOnly))
            {
                return ModuleGlobalWriteDescriptor::read_only();
            }

            return ModuleGlobalWriteDescriptor::found(
                ModuleGlobalMutationPlan::store_existing(
                    module, descriptor.info.storage_location()),
                module->get_or_create_module_globals_validity_cell(thread));
        }
        if(descriptor.is_latent())
        {
            return descriptor.info.has_flag(DescriptorFlag::ReadOnly)
                       ? ModuleGlobalWriteDescriptor::read_only()
                       : ModuleGlobalWriteDescriptor::not_found();
        }
        if(!shape->allows_attribute_add_delete())
        {
            return ModuleGlobalWriteDescriptor::disallowed();
        }

        Shape *next_shape =
            shape->derive_transition(thread, name, ShapeTransitionVerb::Add);
        StorageLocation location = next_shape->resolve_present_property(name);
        assert(location.is_found());
        return ModuleGlobalWriteDescriptor::found(
            ModuleGlobalMutationPlan::add_own_property(next_shape, location));
    }

    ModuleGlobalDeleteDescriptor resolve_module_global_delete_descriptor(
        ThreadState *thread, ModuleObject *module, TValue<String> name)
    {
        assert(module != nullptr);
        Shape *shape = module->get_shape();
        if(!shape->allows_attribute_add_delete())
        {
            return ModuleGlobalDeleteDescriptor::disallowed();
        }

        DescriptorLookup descriptor =
            shape->lookup_descriptor_including_latent(name);
        if(!descriptor.is_present())
        {
            return descriptor.is_latent() &&
                           descriptor.info.has_flag(DescriptorFlag::ReadOnly)
                       ? ModuleGlobalDeleteDescriptor::read_only()
                       : ModuleGlobalDeleteDescriptor::not_found();
        }
        if(descriptor.info.has_flag(DescriptorFlag::SpecialMutate))
        {
            switch(descriptor.info.special_kind())
            {
                case DescriptorSpecialKind::ModuleBuiltins:
                    {
                        module
                            ->invalidate_module_builtins_binding_validity_cell();
                        Shape *next_shape = shape->derive_transition(
                            thread, name, ShapeTransitionVerb::Delete);
                        return ModuleGlobalDeleteDescriptor::found(
                            ModuleGlobalMutationPlan::delete_own_property(
                                next_shape,
                                descriptor.info.storage_location()));
                    }
                case DescriptorSpecialKind::ShapeClass:
                case DescriptorSpecialKind::SlotDict:
                    return ModuleGlobalDeleteDescriptor::read_only();
                case DescriptorSpecialKind::None:
                    break;
            }
            __builtin_unreachable();
        }
        if(descriptor.info.has_flag(DescriptorFlag::ReadOnly))
        {
            return ModuleGlobalDeleteDescriptor::read_only();
        }

        Shape *next_shape =
            shape->derive_transition(thread, name, ShapeTransitionVerb::Delete);
        return ModuleGlobalDeleteDescriptor::found(
            ModuleGlobalMutationPlan::delete_own_property(
                next_shape, descriptor.info.storage_location()));
    }

    Value load_module_global_from_slot_plan(const ModuleGlobalSlotPlan &plan)
    {
        assert(plan.storage_owner != nullptr);
        return plan.storage_owner->read_storage_location(plan.storage_location);
    }

    Value load_module_global_from_plan(const ModuleGlobalReadPlan &plan)
    {
        switch(plan.kind)
        {
            case ModuleGlobalReadPlanKind::Slot:
                return load_module_global_from_slot_plan(plan.slot_plan);
            case ModuleGlobalReadPlanKind::Missing:
            case ModuleGlobalReadPlanKind::UncacheableBuiltinsObject:
                return Value::not_present();
        }
        __builtin_unreachable();
    }

    bool store_module_global_from_plan(ThreadState *thread,
                                       ModuleObject *module,
                                       const ModuleGlobalMutationPlan &plan,
                                       Value value)
    {
        value.assert_not_vm_sentinel();
        switch(plan.kind)
        {
            case ModuleGlobalMutationPlanKind::StoreExisting:
                store_module_global_from_store_existing_plan(
                    thread, plan.store_existing_plan, value);
                return true;
            case ModuleGlobalMutationPlanKind::AddOwnProperty:
                {
                    assert(module != nullptr);
                    assert(plan.next_shape != nullptr);
                    assert(plan.storage_location.kind == StorageKind::Inline);
                    module->set_shape(thread, plan.next_shape);
                    module->write_empty_storage_location(
                        thread, plan.storage_location, value);
                    return true;
                }
            case ModuleGlobalMutationPlanKind::DeleteOwnProperty:
                return false;
        }
        __builtin_unreachable();
    }

    bool delete_module_global_from_plan(ThreadState *thread,
                                        ModuleObject *module,
                                        const ModuleGlobalMutationPlan &plan)
    {
        if(plan.kind != ModuleGlobalMutationPlanKind::DeleteOwnProperty)
        {
            return false;
        }
        assert(module != nullptr);
        assert(plan.next_shape != nullptr);
        module->set_shape(thread, plan.next_shape);
        module->write_storage_location(thread, plan.storage_location,
                                       Value::not_present());
        return true;
    }

    Value load_module_global(ThreadState *thread, ModuleObject *module,
                             TValue<String> name)
    {
        ModuleGlobalReadDescriptor descriptor =
            resolve_module_global_read_descriptor(thread, module, name);
        return load_module_global_from_plan(descriptor.plan);
    }

    bool store_module_global(ThreadState *thread, ModuleObject *module,
                             TValue<String> name, Value value)
    {
        ModuleGlobalWriteDescriptor descriptor =
            resolve_module_global_write_descriptor(thread, module, name);
        if(!descriptor.is_found())
        {
            return false;
        }
        return store_module_global_from_plan(thread, module, descriptor.plan,
                                             value);
    }

    bool delete_module_global(ThreadState *thread, ModuleObject *module,
                              TValue<String> name)
    {
        ModuleGlobalDeleteDescriptor descriptor =
            resolve_module_global_delete_descriptor(thread, module, name);
        if(!descriptor.is_found())
        {
            return false;
        }
        return delete_module_global_from_plan(thread, module, descriptor.plan);
    }

}  // namespace cl
