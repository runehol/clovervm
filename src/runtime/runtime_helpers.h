#ifndef CL_RUNTIME_HELPERS_H
#define CL_RUNTIME_HELPERS_H

#include "builtin_types/str.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"

namespace cl
{
    inline VirtualMachine *active_vm()
    {
        return active_thread()->get_machine();
    }

    template <typename Source>
    TValue<String> interned_string(ThreadState *thread, const Source &str)
    {
        return thread->get_machine()->get_or_create_interned_string_value(str);
    }

    template <typename Source> TValue<String> interned_string(const Source &str)
    {
        return interned_string(active_thread(), str);
    }

    template <typename Source>
    TValue<String> string_value(ThreadState *thread, const Source &str)
    {
        return thread->make_object_value<String>(str);
    }

}  // namespace cl

#endif  // CL_RUNTIME_HELPERS_H
