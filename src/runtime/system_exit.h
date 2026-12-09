#ifndef CL_SYSTEM_EXIT_H
#define CL_SYSTEM_EXIT_H

#include <clovervm/clovervm.h>

namespace cl
{
    class ThreadState;

    // Consume a pending SystemExit and optionally report it. Other pending
    // exceptions and their caller's exit_code are left intact.
    [[nodiscard]] bool consume_system_exit(ThreadState &thread,
                                           clover_system_exit_output output,
                                           int *exit_code);
}  // namespace cl

#endif  // CL_SYSTEM_EXIT_H
