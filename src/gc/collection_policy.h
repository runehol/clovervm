#ifndef CL_COLLECTION_POLICY_H
#define CL_COLLECTION_POLICY_H

#include "gc/collection_statistics.h"
#include "memory/allocation_pressure.h"
#include "memory/safepoint_requests.h"

#include <cstdint>
#include <optional>

namespace cl::gc
{
    // VM-owned. Heaps borrow their counter for their entire lifetime.
    class CollectionPolicy
    {
    public:
        explicit CollectionPolicy(SafepointRequests &requests);

        // Until automatic minor collection, both spaces share one budget.
        AllocationPressure &nursery_pressure() { return pressure_; }
        AllocationPressure &stable_pressure() { return pressure_; }

        // Inspect only at a committed safepoint with requesters quiescent.
        std::optional<CollectionKind>
        select(const SafepointRequests &requests) const;
        void completed(const CollectionSample &sample);
        const CollectionStatistics &statistics() const { return statistics_; }

        void set_allocation_budget_for_testing(uint64_t bytes)
        {
            pressure_.set_budget(bytes);
        }

    private:
        AllocationPressure pressure_;
        CollectionStatistics statistics_;
    };
}  // namespace cl::gc

#endif  // CL_COLLECTION_POLICY_H
