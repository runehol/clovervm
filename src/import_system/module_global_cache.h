#ifndef CL_MODULE_GLOBAL_CACHE_H
#define CL_MODULE_GLOBAL_CACHE_H

#include "import_system/module_global_descriptor.h"
#include "object_model/validity_cell.h"

namespace cl
{
    class ThreadState;
    class CodeObject;

    class ModuleGlobalReadInlineCache
    {
    public:
        ValidityCell *lookup_validity_cell = nullptr;
        ModuleGlobalSlotPlan slot = ModuleGlobalSlotPlan::not_found();

        ALWAYSINLINE bool matches() const
        {
            return lookup_validity_cell != nullptr &&
                   lookup_validity_cell->is_valid();
        }

        void populate(ThreadState *thread, CodeObject *owner,
                      const ModuleGlobalReadDescriptor &descriptor);

        void clear()
        {
            lookup_validity_cell = nullptr;
            slot = ModuleGlobalSlotPlan::not_found();
        }
    };

    class ModuleGlobalMutationInlineCache
    {
    public:
        ValidityCell *lookup_validity_cell = nullptr;
        ModuleGlobalStoreExistingPlan store_existing =
            ModuleGlobalStoreExistingPlan::not_found();

        ALWAYSINLINE bool matches() const
        {
            return lookup_validity_cell != nullptr &&
                   lookup_validity_cell->is_valid();
        }

        void populate(ThreadState *thread, CodeObject *owner,
                      const ModuleGlobalWriteDescriptor &descriptor);

        void clear()
        {
            lookup_validity_cell = nullptr;
            store_existing = ModuleGlobalStoreExistingPlan::not_found();
        }
    };

}  // namespace cl

#endif  // CL_MODULE_GLOBAL_CACHE_H
