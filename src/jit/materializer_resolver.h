#ifndef CL_JIT_MATERIALIZER_RESOLVER_H
#define CL_JIT_MATERIALIZER_RESOLVER_H

#include "jit/materializer_composition.h"
#include "jit/physical_location.h"

#include <cstdint>
#include <variant>
#include <vector>

namespace cl::jit::materializer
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

    struct InsertedCopy
    {
        AllocationType type;
        CopyOperation operation;
    };

    using Copies = std::vector<InsertedCopy>;

    // Same input contract as compose_transfers. Preserve copy order across
    // types.
    Copies lower_transfers(const TransferSequence &phases);
}  // namespace cl::jit::materializer

#endif  // CL_JIT_MATERIALIZER_RESOLVER_H
