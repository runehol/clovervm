#ifndef CL_NATIVE_MODULE_API_INTERNAL_H
#define CL_NATIVE_MODULE_API_INTERNAL_H

#include <clovervm/native_module.h>

namespace cl
{
    class ThreadState;
    class Value;
}  // namespace cl

struct clover_native_module_builder
{
    cl::ThreadState *thread;
    const cl::Value *module_slot;
};

#endif  // CL_NATIVE_MODULE_API_INTERNAL_H
