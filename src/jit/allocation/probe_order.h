#ifndef CL_JIT_ALLOCATION_PROBE_ORDER_H
#define CL_JIT_ALLOCATION_PROBE_ORDER_H

#include "jit/allocation/preferences.h"

#include <absl/container/inlined_vector.h>
#include <cstdint>

namespace cl::jit::allocation
{
    using RegisterProbeOrder = absl::InlinedVector<PhysicalRegister, 32>;

    // For flexible register choices only. The strategy supplies the same
    // counter to all tie groups within one placement decision.
    void build_register_probe_order(const RegisterClassDefinition &registers,
                                    const OccupancyTable &occupancy,
                                    const PlacementPreferences &preferences,
                                    uint64_t rotation_counter,
                                    RegisterProbeOrder &order);
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PROBE_ORDER_H
