#ifndef CL_REFCOUNT_H
#define CL_REFCOUNT_H

#include "object_model/heap_ptr.h"
#include "object_model/value.h"

namespace cl
{

    static inline Value incref_refcounted_ptr(Value v) { return v; }

    static inline Value incref(Value v) { return v; }

    static inline void decref_refcounted_ptr(Value) {}

    static inline void decref(Value) {}

}  // namespace cl

#endif  // CL_REFCOUNT_H
