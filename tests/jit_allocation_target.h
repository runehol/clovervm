#ifndef CL_TESTS_JIT_ALLOCATION_TARGET_H
#define CL_TESTS_JIT_ALLOCATION_TARGET_H

#include "jit/allocation_target.h"

#include <array>

namespace cl::jit::allocation::test
{
    inline constexpr RegisterClass gpr = RegisterClass::GPR;
    inline constexpr RegisterClass simd = RegisterClass::SIMD;
    inline constexpr std::array gprs{PhysicalRegister(gpr, 0),
                                     PhysicalRegister(gpr, 1)};
    inline constexpr std::array simds{PhysicalRegister(simd, 0)};
    inline const AllocationTarget
        target({gpr, gprs, {{gpr, 16}, {gpr, 17}}},
               {simd, simds, {{simd, 30}, {simd, 31}}});
}  // namespace cl::jit::allocation::test

#endif  // CL_TESTS_JIT_ALLOCATION_TARGET_H
