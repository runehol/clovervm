#ifndef CL_JIT_ALLOCATION_OCCUPANCY_H
#define CL_JIT_ALLOCATION_OCCUPANCY_H

#include "jit/allocation/coverage.h"
#include "jit/physical_location.h"
#include "util/dense_id.h"

#include <absl/container/flat_hash_map.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cl::jit::allocation
{
    struct Slice;
    using SliceId = DenseId<Slice>;

    struct OccupiedInterval
    {
        Interval interval;
        SliceId owner;

        friend bool operator==(OccupiedInterval, OccupiedInterval) = default;
    };

    inline OccupiedInterval occupied_interval(const Bundle &bundle,
                                              const SliceCoverage &coverage,
                                              IntervalIndex index,
                                              SliceId owner)
    {
        return {coverage.interval(bundle, index), owner};
    }

    // Disjoint, half-open intervals ordered by start (and thus also by stop).
    using Occupancy = std::vector<OccupiedInterval>;

    class OccupancyTable
    {
    public:
        const Occupancy &lookup(PhysicalLocation location) const
        {
            if(location.is_register())
                return registers_[register_index(location.reg())];
            const auto it = stack_.find(location.stack().byte_offset());
            static const Occupancy empty;
            return it == stack_.end() ? empty : it->second;
        }

        // Stack references may be invalidated by insertion of another cell.
        Occupancy &get_or_create(PhysicalLocation location)
        {
            if(location.is_register())
                return registers_[register_index(location.reg())];
            return stack_[location.stack().byte_offset()];
        }

    private:
        static constexpr size_t per_class =
            PhysicalRegister::MaxRegistersPerClass;
        static size_t register_index(PhysicalRegister reg)
        {
            return static_cast<size_t>(reg.register_class()) * per_class +
                   reg.number();
        }

        std::array<Occupancy,
                   static_cast<size_t>(RegisterClass::Count) * per_class>
            registers_;
        // Distinct whole stack cells have disjoint extents.
        absl::flat_hash_map<int32_t, Occupancy> stack_;
    };
}  // namespace cl::jit::allocation

#endif  // CL_JIT_ALLOCATION_OCCUPANCY_H
