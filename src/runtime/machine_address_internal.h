#ifndef CL_MACHINE_ADDRESS_INTERNAL_H
#define CL_MACHINE_ADDRESS_INTERNAL_H

#include "runtime/machine_address.h"

#include <cassert>
#include <cstdint>

namespace cl::detail
{
    // Construction is confined to code-cache, platform-memory and stack-walk
    // code. Target encoders receive MachineAddress values and cannot derive
    // them from their writable instruction pointers.
    class MachineAddressAccess
    {
    public:
        static MachineAddress from_pointer(const void *pointer)
        {
            assert(pointer != nullptr);
            return MachineAddress(reinterpret_cast<uintptr_t>(pointer));
        }

        static MachineAddress from_bits(uintptr_t bits)
        {
            return MachineAddress(bits);
        }
    };

}  // namespace cl::detail

#endif  // CL_MACHINE_ADDRESS_INTERNAL_H
