#include "jit/aarch64_jit_entry.h"

#include "bytecode/code_object.h"
#include "runtime/machine_address_internal.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cl::jit
{
    static_assert(FrameHeaderCompiledReturnPcOffset * sizeof(Value) == 8);
    static_assert(parameter_register(0) * sizeof(Value) == 16);

#if defined(__aarch64__)
#define CL_NATIVE_ADAPTER_ARITY(n)                                             \
    extern "C" void cl_jit_to_intrinsic##n();                                  \
    extern "C" void cl_jit_to_extension##n();
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY

    extern "C" void cl_aarch64_jit_side_exit();

    extern "C" void cl_aarch64_jit_tail_enter_interpreter_0();
    extern "C" void cl_aarch64_jit_tail_enter_interpreter_2();
    extern "C" void cl_aarch64_jit_tail_enter_interpreter_4();
    extern "C" void cl_aarch64_jit_tail_enter_interpreter_6();
    extern "C" void cl_aarch64_jit_tail_enter_interpreter_8();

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
        switch(aarch64_entry_stack_adjustment_slots(logical_arity))
        {
            case 0:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_0);
            case 2:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_2);
            case 4:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_4);
            case 6:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_6);
            default:
                return thunk_address(&cl_aarch64_interpreter_tail_enter_jit_8);
        }
#else
        (void)logical_arity;
        return MachineAddress::null();
#endif
    }

    MachineAddress
    select_aarch64_jit_tail_interpreter_entry_thunk(uint32_t logical_arity)
    {
#if defined(__aarch64__)
        switch(aarch64_entry_stack_adjustment_slots(logical_arity))
        {
            case 0:
                return thunk_address(&cl_aarch64_jit_tail_enter_interpreter_0);
            case 2:
                return thunk_address(&cl_aarch64_jit_tail_enter_interpreter_2);
            case 4:
                return thunk_address(&cl_aarch64_jit_tail_enter_interpreter_4);
            case 6:
                return thunk_address(&cl_aarch64_jit_tail_enter_interpreter_6);
            default:
                return thunk_address(&cl_aarch64_jit_tail_enter_interpreter_8);
        }
#else
        (void)logical_arity;
        return MachineAddress::null();
#endif
    }

    MachineAddress select_aarch64_jit_to_intrinsic_entry(uint32_t arity)
    {
#if defined(__aarch64__)
        static constexpr auto entries = std::array{
#define CL_NATIVE_ADAPTER_ARITY(n) &cl_jit_to_intrinsic##n,
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
        };
        assert(arity < entries.size());
        return thunk_address(entries[arity]);
#else
        (void)arity;
        return MachineAddress::null();
#endif
    }

    MachineAddress select_aarch64_jit_to_extension_entry(uint32_t arity)
    {
#if defined(__aarch64__)
        static constexpr auto entries = std::array{
#define CL_NATIVE_ADAPTER_ARITY(n) &cl_jit_to_extension##n,
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
        };
        assert(arity < entries.size());
        return thunk_address(entries[arity]);
#else
        (void)arity;
        return MachineAddress::null();
#endif
    }

    MachineAddress aarch64_jit_side_exit_target()
    {
#if defined(__aarch64__)
        return cl::detail::MachineAddressAccess::from_pointer(
            reinterpret_cast<const void *>(&cl_aarch64_jit_side_exit));
#else
        return MachineAddress::null();
#endif
    }

}  // namespace cl::jit
