#ifndef CL_GC_MODULE_H
#define CL_GC_MODULE_H

#include "object_model/value.h"

namespace cl
{
    class ModuleObject;
    class ThreadState;

    [[nodiscard]] Value install_gc_functions(ThreadState *thread,
                                             ModuleObject *module);
}  // namespace cl

#endif
