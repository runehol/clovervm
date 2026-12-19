#ifndef CL_COLLECTION_POLICY_H
#define CL_COLLECTION_POLICY_H

#include "build_config.h"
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

        AllocationPressure &nursery_pressure() { return nursery_; }
        AllocationPressure &stable_pressure()
        {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
            return stable_;
#else
            return nursery_;
#endif
        }

        // Inspect only at a committed safepoint with requesters quiescent.
        std::optional<CollectionKind>
        select(const SafepointRequests &requests) const;
        void completed(const CollectionSample &sample);
        const CollectionStatistics &statistics() const { return statistics_; }

        void set_allocation_budget_for_testing(uint64_t bytes)
        {
            nursery_.set_budget(bytes);
#if CLOVERVM_ENABLE_GENERATIONAL_GC
            stable_.set_budget(bytes);
#endif
        }

    private:
        CollectionKind select_for_pressure() const;

        AllocationPressure nursery_;
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        AllocationPressure stable_;
        static constexpr unsigned MinorLimit = 8;
        unsigned minors_since_full_ = 0;
#endif
        CollectionStatistics statistics_;
    };
}  // namespace cl::gc

#endif  // CL_COLLECTION_POLICY_H
