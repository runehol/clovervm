#ifndef CL_AARCH64_JIT_ENTRY_H
#define CL_AARCH64_JIT_ENTRY_H

#include "runtime/machine_address.h"

#include <cstdint>

namespace cl::jit
{
    inline constexpr uint32_t MaxRegisterEntryParameters = 8;

    MachineAddress
    select_aarch64_interpreter_tail_jit_entry_thunk(uint32_t logical_arity);

    MachineAddress aarch64_jit_side_exit_target();

}  // namespace cl::jit

#endif  // CL_AARCH64_JIT_ENTRY_H
