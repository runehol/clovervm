#ifndef CL_FUNCTION_CALL_ADAPTATION_H
#define CL_FUNCTION_CALL_ADAPTATION_H

#include <cstdint>

namespace cl
{
    // Nonnegative destinations index the argument vector. The sign bit selects
    // **kwargs.
    inline constexpr int32_t UnmatchedKeyword = -1;

    enum class FunctionCallAdaptation : uint8_t
    {
        FixedArity,
        Defaultable,
        Full,
    };
}  // namespace cl

#endif
