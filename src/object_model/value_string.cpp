#include "object_model/value_string.h"

#include "builtin_types/str.h"
#include "runtime/exception_propagation.h"
#include "runtime/protocol_helper_functions.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"

namespace cl
{
    static Value value_to_dunder_string(ThreadState *thread, Value value,
                                        const wchar_t *name,
                                        const wchar_t *error_message)
    {
        Value result =
            call_special_method(*thread, value, interned_string(thread, name));
        CL_PROPAGATE_EXCEPTION(result);
        if(!has_native_layout<String>(result))
        {
            return thread->set_pending_builtin_exception_string(L"TypeError",
                                                                error_message);
        }
        return result;
    }

    Value value_to_repr_string(ThreadState *thread, Value value)
    {
        return value_to_dunder_string(thread, value, L"__repr__",
                                      L"__repr__ returned non-str");
    }

    Value value_to_repr_string(Value value)
    {
        return value_to_repr_string(active_thread(), value);
    }

    Value value_to_str_string(ThreadState *thread, Value value)
    {
        return value_to_dunder_string(thread, value, L"__str__",
                                      L"__str__ returned non-str");
    }

    Value value_to_str_string(Value value)
    {
        return value_to_str_string(active_thread(), value);
    }

}  // namespace cl
