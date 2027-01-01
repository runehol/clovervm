#ifndef CL_JIT_AARCH64_TRANSITION_H
#define CL_JIT_AARCH64_TRANSITION_H

#include "jit/resolved_location.h"
#include "jit/side_exit_binding.h"
#include "jit/transition_program.h"

#include <cstddef>
#include <cstdint>

namespace cl::jit
{
    // The AArch64 side-exit thunk saves one 64-bit slot per architectural
    // register. GPRs occupy the first half and the low 64 bits of SIMD
    // registers occupy the second half.
    constexpr int16_t AArch64TransitionGPRBase = 0;
    constexpr int16_t AArch64TransitionSIMDBase = 32;
    constexpr size_t AArch64TransitionRegisterSlotCount = 64;

    TransitionLocation aarch64_transition_location(ResolvedLocation location,
                                                   int32_t fp_delta_slots = 0);

    SideExitBindings
    build_aarch64_side_exit_bindings(const ControlFlowGraph &graph,
                                     const EffectiveAssignments &assignments,
                                     int32_t delta = 0);

}  // namespace cl::jit

#endif  // CL_JIT_AARCH64_TRANSITION_H
