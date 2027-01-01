#include "jit/aarch64_jit_entry.h"

#include "bytecode/code_object.h"
#include "runtime/machine_address_internal.h"

#include <cstddef>
#include <cstdint>

namespace cl::jit
{
    static_assert(FrameHeaderCompiledReturnPcOffset * sizeof(Value) == 8);
    static_assert(parameter_register(0) * sizeof(Value) == 16);

#if defined(__aarch64__)
    extern "C" void cl_aarch64_jit_side_exit();

    extern "C" PRESERVE_NONE Value cl_aarch64_interpreter_tail_enter_jit_0(
        Value, Value *, const uint8_t *, void *, CodeObject *, ThreadState *);
    extern "C" PRESERVE_NONE Value cl_aarch64_interpreter_tail_enter_jit_2(
        Value, Value *, const uint8_t *, void *, CodeObject *, ThreadState *);
    extern "C" PRESERVE_NONE Value cl_aarch64_interpreter_tail_enter_jit_4(
        Value, Value *, const uint8_t *, void *, CodeObject *, ThreadState *);
    extern "C" PRESERVE_NONE Value cl_aarch64_interpreter_tail_enter_jit_6(
        Value, Value *, const uint8_t *, void *, CodeObject *, ThreadState *);
    extern "C" PRESERVE_NONE Value cl_aarch64_interpreter_tail_enter_jit_8(
        Value, Value *, const uint8_t *, void *, CodeObject *, ThreadState *);

    namespace
    {
        template <typename Thunk> MachineAddress thunk_address(Thunk thunk)
        {
            return cl::detail::MachineAddressAccess::from_pointer(
                reinterpret_cast<const void *>(thunk));
        }
    }  // namespace
#endif

    MachineAddress
    select_aarch64_interpreter_tail_jit_entry_thunk(uint32_t logical_arity)
    {
#if defined(__aarch64__)
        switch(logical_arity)
        {
            case 0:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_0);
            case 1:
            case 2:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_2);
            case 3:
            case 4:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_4);
            case 5:
            case 6:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_6);
            case 7:
            case 8:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_8);
            default:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_8);
        }
#else
        (void)logical_arity;
        return cl::detail::MachineAddressAccess::from_bits(0);
#endif
    }

    MachineAddress aarch64_jit_side_exit_target()
    {
#if defined(__aarch64__)
        return cl::detail::MachineAddressAccess::from_pointer(
            reinterpret_cast<const void *>(&cl_aarch64_jit_side_exit));
#else
        return cl::detail::MachineAddressAccess::from_bits(0);
#endif
    }

}  // namespace cl::jit
