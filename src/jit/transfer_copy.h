#ifndef CL_JIT_TRANSFER_COPY_H
#define CL_JIT_TRANSFER_COPY_H

#include "jit/physical_location.h"

#include <cstdint>
#include <variant>

namespace cl::jit
{
    // The enclosing copy supplies the register class for each symbolic role.
    enum class ScratchRegister : uint8_t
    {
        Saved,
        Temporary,
    };

    using AnyRegister = std::variant<PhysicalRegister, ScratchRegister>;

    struct Mov
    {
        AnyRegister destination;
        AnyRegister source;
    };

    struct LoadStack
    {
        AnyRegister destination;
        StackLocation source;
    };

    struct StoreStack
    {
        StackLocation destination;
        AnyRegister source;
    };

    using CopyOperation = std::variant<Mov, LoadStack, StoreStack>;
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_COPY_H
