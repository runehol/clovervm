#ifndef CL_JIT_ALLOCATION_TYPE_H
#define CL_JIT_ALLOCATION_TYPE_H

#include "jit/physical_register.h"
#include "runtime/fatal.h"

#include <cstdint>

namespace cl::jit
{
    enum class AllocationType : uint8_t
    {
        GPR32Raw,
        GPR64Raw,
        GPR64Tagged,
        SIMD64,
        SIMD128,
    };

    // The legacy allocator has no taggedness information.
    constexpr AllocationType allocation_type_64(RegisterClass cls)
    {
        switch(cls)
        {
            case RegisterClass::GPR:
                return AllocationType::GPR64Raw;
            case RegisterClass::SIMD:
                return AllocationType::SIMD64;
            case RegisterClass::Count:
                break;
        }
        fatal("invalid JIT register class");
    }

    constexpr RegisterClass register_class(AllocationType type)
    {
        switch(type)
        {
            case AllocationType::GPR32Raw:
            case AllocationType::GPR64Raw:
            case AllocationType::GPR64Tagged:
                return RegisterClass::GPR;
            case AllocationType::SIMD64:
            case AllocationType::SIMD128:
                return RegisterClass::SIMD;
        }
        fatal("invalid JIT allocation type");
    }

    constexpr uint8_t byte_width(AllocationType type)
    {
        switch(type)
        {
            case AllocationType::GPR32Raw:
                return 4;
            case AllocationType::GPR64Raw:
            case AllocationType::GPR64Tagged:
            case AllocationType::SIMD64:
                return 8;
            case AllocationType::SIMD128:
                return 16;
        }
        fatal("invalid JIT allocation type");
    }

    // Widths share the pair reserved by RegisterClassDefinition.
    constexpr ScratchPair scratch_for(MaterializationScratch scratch,
                                      AllocationType type)
    {
        switch(register_class(type))
        {
            case RegisterClass::GPR:
                return scratch.gpr;
            case RegisterClass::SIMD:
                return scratch.simd;
            case RegisterClass::Count:
                break;
        }
        fatal("invalid JIT scratch register class");
    }
}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_TYPE_H
