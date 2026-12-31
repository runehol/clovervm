#ifndef CL_JIT_ALLOCATION_TARGET_H
#define CL_JIT_ALLOCATION_TARGET_H

#include "jit/allocation_type.h"
#include "jit/physical_location.h"
#include "jit/physical_register.h"
#include "runtime/fatal.h"

#include <utility>

namespace cl::jit
{
    // All widths in a class share one ordered pool and scratch pair.
    class AllocationTarget
    {
    public:
        AllocationTarget(RegisterClassDefinition gpr,
                         RegisterClassDefinition simd)
            : gpr_(std::move(gpr)), simd_(std::move(simd))
        {
            if(gpr_.register_class() != RegisterClass::GPR ||
               simd_.register_class() != RegisterClass::SIMD)
                fatal("invalid JIT allocation target register classes");
        }

        const RegisterClassDefinition &register_class(RegisterClass cls) const
        {
            switch(cls)
            {
                case RegisterClass::GPR:
                    return gpr_;
                case RegisterClass::SIMD:
                    return simd_;
                case RegisterClass::Count:
                    break;
            }
            fatal("invalid JIT register class");
        }

        MaterializationScratch materialization_scratch() const
        {
            return {gpr_.scratch(), simd_.scratch()};
        }

        bool valid_fixed(AllocationType type, PhysicalLocation location) const
        {
            // Only the allocator can create spill slots.
            if(location.is_stack())
                return location.stack().kind() != StackLocationKind::SpillSlot;

            // An ABI may require a register outside the allocatable pool.
            const PhysicalRegister reg = location.reg();
            if(reg.register_class() != cl::jit::register_class(type))
                return false;
            const ScratchPair scratch =
                register_class(reg.register_class()).scratch();
            return reg != scratch.saved && reg != scratch.temporary;
        }

    private:
        RegisterClassDefinition gpr_;
        RegisterClassDefinition simd_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_ALLOCATION_TARGET_H
