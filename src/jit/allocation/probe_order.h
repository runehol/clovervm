#ifndef CL_JIT_ALLOCATION_PROBE_ORDER_H
#define CL_JIT_ALLOCATION_PROBE_ORDER_H

#include "jit/allocation/preferences.h"

#include <absl/container/inlined_vector.h>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace cl::jit::allocation
{
    using RegisterProbeOrder = absl::InlinedVector<PhysicalRegister, 32>;

    // Reuse the collected preferences as scratch after register probes fail.
    // Returns preferred slots first, then remaining slots in creation order.
    class SpillProbeOrder
    {
    public:
        SpillProbeOrder(PlacementPreferences &preferences, AllocationType type,
                        const SpillRegion &spills);
        std::optional<PhysicalLocation> next();

    private:
        const PlacementPreferences &preferred_;
        AllocationType type_;
        const SpillRegion &spills_;
        size_t candidate_ = 0;
        size_t slot_ = 0;
    };

    // Reusable for flexible choices. Fixed requirements bypass this order.
    class ProbeOrder
    {
    public:
        void build(const RegisterClassDefinition &registers,
                   const OccupancyTable &occupancy,
                   const PlacementPreferences &preferences,
                   uint64_t rotation_counter, AllocationGroup group,
                   AllocationType type, const SpillRegion &spills);

        // Use the unchanged region from build(). A fresh slot is a fallback
        // only after all existing candidates have been exhausted.
        std::optional<PhysicalLocation> next(const SpillRegion &spills);

    private:
        PlacementPreferences preferred_;
        RegisterProbeOrder ordinary_;
        RegisterProbeOrder unused_preserved_;
        std::optional<AllocationType> spill_type_;
        size_t candidate_ = 0;
        size_t slot_ = 0;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_PROBE_ORDER_H
