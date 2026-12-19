#ifndef CL_COLLECTION_POLICY_H
#define CL_COLLECTION_POLICY_H

#include "memory/allocation_pressure.h"
#include "memory/safepoint_requests.h"

#include <cstdint>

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

        void completed_full() { pressure_.reset(); }

        void set_allocation_budget_for_testing(uint64_t bytes)
        {
            pressure_.set_budget(bytes);
        }

    private:
        AllocationPressure pressure_;
    };
}  // namespace cl::gc

#endif  // CL_COLLECTION_POLICY_H
