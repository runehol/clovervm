#ifndef CL_ALLOCATION_PRESSURE_H
#define CL_ALLOCATION_PRESSURE_H

#include "memory/heap_constants.h"
#include "memory/safepoint_requests.h"

#include <cstddef>

namespace cl
{
    // Shared by a VM's young and stable heaps. The single mutator charges
    // acquired slab capacity. The collector resets the budget after sweeping.
    class AllocationPressure
    {
    public:
        explicit AllocationPressure(SafepointRequests &requests,
                                    size_t budget = DefaultAllocationBudget)
            : requests(requests), budget(budget), remaining(budget)
        {
        }

        void account(size_t bytes)
        {
            if(remaining == 0)
                return;
            if(bytes >= remaining)
            {
                remaining = 0;
                requests.request(SafepointAction::Collection);
                return;
            }
            remaining -= bytes;
        }

        void reset() { remaining = budget; }

        void set_budget(size_t bytes)
        {
            budget = bytes;
            reset();
        }

    private:
        SafepointRequests &requests;
        size_t budget;
        size_t remaining;
    };
}  // namespace cl

#endif  // CL_ALLOCATION_PRESSURE_H
