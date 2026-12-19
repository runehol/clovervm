#include "gc/collection_policy.h"

namespace cl::gc
{
    CollectionPolicy::CollectionPolicy(SafepointRequests &requests)
        : nursery_(requests), stable_(requests)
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
            return CollectionKind::Minor;
        return std::nullopt;
    }

    CollectionKind CollectionPolicy::select_for_pressure() const
    {
        // A stable crossing needs a sweep even if the nursery crossed too.
        if(!stable_.over_budget() && minors_since_full_ < MinorLimit)
            return CollectionKind::Minor;
        return CollectionKind::Full;
    }

    void CollectionPolicy::completed(const CollectionSample &sample)
    {
        statistics_.record(sample);
        nursery_.reset();
        if(sample.kind == CollectionKind::Full)
        {
            stable_.reset();
            minors_since_full_ = 0;
        }
        else if(minors_since_full_ < MinorLimit)
            ++minors_since_full_;
    }
}  // namespace cl::gc
