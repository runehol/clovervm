#ifndef CL_AARCH64_CALLING_CONVENTION_H
#define CL_AARCH64_CALLING_CONVENTION_H

#include <algorithm>
#include <cstdint>

namespace cl::jit
{
    inline constexpr uint32_t MaxRegisterEntryParameters = 8;

    constexpr uint32_t aarch64_register_parameter_count(uint32_t arity)
    {
        return std::min(arity, MaxRegisterEntryParameters);
    }

    constexpr uint32_t aarch64_stack_parameter_count(uint32_t arity)
    {
        return arity - aarch64_register_parameter_count(arity);
    }

}  // namespace cl::jit

#endif  // CL_AARCH64_CALLING_CONVENTION_H
