#ifndef CL_AARCH64_JIT_ENTRY_H
#define CL_AARCH64_JIT_ENTRY_H

#include "bytecode/code_object.h"
#include "jit/aarch64_calling_convention.h"
#include "runtime/machine_address.h"

#include <cstdint>

namespace cl::jit
{
    constexpr uint32_t aarch64_entry_stack_adjustment_slots(uint32_t arity)
    {
        return round_up_to_abi_alignment(
            aarch64_register_parameter_count(arity));
    }

    // Leave the compiled record in place as the adapter frame. The new
    // interpreter record and its full argument vector sit below it.
    constexpr uint32_t aarch64_recovery_delta_slots(uint32_t arity)
    {
        return FrameAboveFpSlots + round_up_to_abi_alignment(arity);
    }

    MachineAddress
    select_aarch64_interpreter_tail_jit_entry_thunk(uint32_t logical_arity);

    MachineAddress
    select_aarch64_jit_tail_interpreter_entry_thunk(uint32_t logical_arity);

    MachineAddress select_aarch64_jit_to_intrinsic_entry(uint32_t arity);
    MachineAddress select_aarch64_jit_to_extension_entry(uint32_t arity);

    MachineAddress aarch64_jit_side_exit_target();

}  // namespace cl::jit

#endif  // CL_AARCH64_JIT_ENTRY_H
