#include "gc/collection_policy.h"

#include "build_config.h"

namespace cl::gc
{
    CollectionPolicy::CollectionPolicy(SafepointRequests &requests)
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        : nursery_(requests), stable_(requests)
#else
        : nursery_(requests)
#endif
    {
    }

    std::optional<CollectionKind>
    CollectionPolicy::select(const SafepointRequests &requests) const
    {
        if(requests.requested(SafepointAction::ExplicitFullCollection))
            return CollectionKind::Full;
        if(requests.requested(SafepointAction::AllocationPressure))
            return select_for_pressure();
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

    CollectionKind CollectionPolicy::select_for_pressure() const
    {
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        // A stable crossing needs a sweep even if the nursery crossed too.
        if(!stable_.over_budget() && minors_since_full_ < MinorLimit)
            return CollectionKind::Minor;
#endif
        return CollectionKind::Full;
    }

    void CollectionPolicy::completed(const CollectionSample &sample)
    {
        statistics_.record(sample);
        nursery_.reset();
#if CLOVERVM_ENABLE_GENERATIONAL_GC
        if(sample.kind == CollectionKind::Full)
        {
            stable_.reset();
            minors_since_full_ = 0;
        }
        else if(minors_since_full_ < MinorLimit)
            ++minors_since_full_;
#endif
    }
}  // namespace cl::gc
