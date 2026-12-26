#ifndef CL_STR_PERCENT_FORMAT_H
#define CL_STR_PERCENT_FORMAT_H

#include "object_model/typed_value.h"

namespace cl
{
    class String;
    class ThreadState;

    [[nodiscard]] Value format_percent_string(ThreadState *thread,
                                              TValue<String> format,
                                              Value arguments);
}  // namespace cl

#endif  // CL_STR_PERCENT_FORMAT_H
