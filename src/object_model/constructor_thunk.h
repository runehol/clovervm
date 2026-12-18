#ifndef CL_CONSTRUCTOR_THUNK_H
#define CL_CONSTRUCTOR_THUNK_H

#include "object_model/function.h"
#include "object_model/typed_value.h"

namespace cl
{
    class ClassObject;
    class VirtualMachine;

    Expected<TValue<Function>> make_init_only_constructor_thunk_function(
        ThreadState *thread, ClassObject *cls, Optional<TValue<Function>> init);
    Expected<TValue<Function>> make_os_error_constructor_thunk_function(
        ThreadState *thread, VirtualMachine *vm, ClassObject *cls,
        TValue<Function> init);
    Expected<TValue<Function>> make_allocating_constructor_thunk_function(
        ThreadState *thread, VirtualMachine *vm, ClassObject *cls,
        TValue<Function> init, IntrinsicFunction1 allocator);
    Expected<TValue<Function>> make_new_only_constructor_thunk_function(
        ThreadState *thread, ClassObject *cls, TValue<Function> new_);
}  // namespace cl

#endif  // CL_CONSTRUCTOR_THUNK_H
