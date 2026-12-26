#ifndef CL_JIT_REGISTER_ALLOCATION_ERROR_H
#define CL_JIT_REGISTER_ALLOCATION_ERROR_H

#include <cstdint>

namespace cl::jit
{
    enum class RegisterAllocationError : uint8_t
    {
        UnsupportedSnapshotConsumer,
        UnsupportedSameAsInput,
        RequiresConstraintFixup,
        RequiresSplittingOrSpilling,
        MissingBytecodeStateOrder,
        FrameOffsetOverflow,
        UnsupportedEntryArity,
        UnsatisfiableRegisterConstraints,
    };
}  // namespace cl::jit

#endif  // CL_JIT_REGISTER_ALLOCATION_ERROR_H
