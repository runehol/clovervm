#ifndef CL_MODULE_GLOBAL_H
#define CL_MODULE_GLOBAL_H

#include "builtin_types/module_object.h"
#include "import_system/module_global_descriptor.h"
#include "object_model/property_storage.h"
#include "object_model/typed_value.h"
#include "object_model/value.h"
#include <cassert>

namespace cl
{
    class String;

    ModuleGlobalReadDescriptor resolve_module_global_read_descriptor(
        ThreadState *thread, ModuleObject *module, TValue<String> name);
    ModuleGlobalWriteDescriptor resolve_module_global_write_descriptor(
        ThreadState *thread, ModuleObject *module, TValue<String> name);
    ModuleGlobalDeleteDescriptor
    resolve_module_global_delete_descriptor(ModuleObject *module,
                                            TValue<String> name);

    Value load_module_global_from_slot_plan(const ModuleGlobalSlotPlan &plan);
    Value load_module_global_from_plan(const ModuleGlobalReadPlan &plan);
    ALWAYSINLINE void store_module_global_from_store_existing_plan(
        ThreadState *thread, const ModuleGlobalStoreExistingPlan &plan,
        Value value)
    {
        assert(plan.storage_owner != nullptr);
        plan.storage_owner->write_storage_location(
            thread, plan.storage_location(), value);
    }

    bool store_module_global_from_plan(ThreadState *thread,
                                       ModuleObject *module,
                                       const ModuleGlobalMutationPlan &plan,
                                       Value value);
    bool delete_module_global_from_plan(ThreadState *thread,
                                        ModuleObject *module,
                                        const ModuleGlobalMutationPlan &plan);

    Value load_module_global(ThreadState *thread, ModuleObject *module,
                             TValue<String> name);
    bool store_module_global(ThreadState *thread, ModuleObject *module,
                             TValue<String> name, Value value);
    bool delete_module_global(ThreadState *thread, ModuleObject *module,
                              TValue<String> name);

}  // namespace cl

#endif  // CL_MODULE_GLOBAL_H
