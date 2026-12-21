#ifndef CL_JIT_TRANSFER_RESOLVER_H
#define CL_JIT_TRANSFER_RESOLVER_H

#include "jit/transfer_schedule.h"

#include <cstdint>
#include <variant>
#include <vector>

namespace cl::jit
{
    // Each role belongs to the register class of its enclosing copy list.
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

    using InsertedCopy = std::variant<Mov, LoadStack, StoreStack>;

    struct Copies
    {
        std::vector<InsertedCopy> gpr;
        std::vector<InsertedCopy> simd;

        bool empty() const { return gpr.empty() && simd.empty(); }
    };

    Copies lower_transfers(const TransferSequence &phases);
}  // namespace cl::jit

#endif  // CL_JIT_TRANSFER_RESOLVER_H
