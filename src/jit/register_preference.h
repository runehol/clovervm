#ifndef CL_JIT_REGISTER_PREFERENCE_H
#define CL_JIT_REGISTER_PREFERENCE_H

#include <cstdint>

namespace cl::jit
{
    // Only AnyLocation permits both register and stack residency.
    enum class RegisterPreference : uint8_t
    {
        None,
        PreferRegister,
    };
}  // namespace cl::jit

#endif  // CL_JIT_REGISTER_PREFERENCE_H
