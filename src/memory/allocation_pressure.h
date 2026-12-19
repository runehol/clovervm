#ifndef CL_ALLOCATION_PRESSURE_H
#define CL_ALLOCATION_PRESSURE_H

#include "memory/heap_constants.h"
#include "memory/safepoint_requests.h"

#include <atomic>
#include <cstdint>

namespace cl
{
    // A VM's young and stable heaps can charge slab acquisitions concurrently.
    // Only the byte count is shared through the atomic. SafepointRequests
    // publishes the collection request.
    class AllocationPressure
    {
    public:
        explicit AllocationPressure(SafepointRequests &requests,
                                    uint64_t budget = DefaultAllocationBudget)
            : requests(requests), budget(budget)
        {
        }

        void account(uint64_t bytes)
        {
            uint64_t before =
                allocated.fetch_add(bytes, std::memory_order_relaxed);
            if(before < budget && bytes >= budget - before)
                requests.request(SafepointAction::AllocationPressure);
        }

        bool over_budget() const
        {
            return budget != 0 &&
                   allocated.load(std::memory_order_relaxed) >= budget;
        }

        // Reset and change the budget only while all mutators are quiescent.
        void reset() { allocated.store(0, std::memory_order_relaxed); }

        void set_budget(uint64_t bytes)
        {
            budget = bytes;
            reset();
        }

    private:
        SafepointRequests &requests;
        uint64_t budget;
        std::atomic<uint64_t> allocated{0};
    };
}  // namespace cl

#endif  // CL_ALLOCATION_PRESSURE_H
