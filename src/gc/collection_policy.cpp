#include "gc/collection_policy.h"

#include "build_config.h"

namespace cl::gc
{
    CollectionPolicy::CollectionPolicy(SafepointRequests &requests)
        : pressure_(requests, SafepointAction::AllocationPressure)
    {
    }

    std::optional<CollectionKind>
    CollectionPolicy::select(const SafepointRequests &requests) const
    {
        // The shared budget includes stable allocations, so pressure
        // always requires a sweep, even alongside an explicit minor.
        if(requests.requested(SafepointAction::ExplicitFullCollection) ||
           requests.requested(SafepointAction::AllocationPressure))
            return CollectionKind::Full;
        if(requests.requested(SafepointAction::ExplicitMinorCollection))
        {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
            return CollectionKind::Minor;
#else
            return CollectionKind::Full;
#endif
        }
        return std::nullopt;
    }

    void CollectionPolicy::completed(const CollectionSample &sample)
    {
        statistics_.record(sample);
        // Only a full sweep restores the shared allocation budget.
        if(sample.kind == CollectionKind::Full)
            pressure_.reset();
    }
}  // namespace cl::gc
