#include "gc/collection_policy.h"

namespace cl::gc
{
    CollectionPolicy::CollectionPolicy(SafepointRequests &requests)
        : pressure_(requests, SafepointAction::AllocationPressure)
    {
    }

    std::optional<CollectionKind>
    CollectionPolicy::select(const SafepointRequests &requests) const
    {
        // Both builds still traverse the full graph, even for a minor request.
        if(requests.requested(SafepointAction::ExplicitFullCollection) ||
           requests.requested(SafepointAction::AllocationPressure) ||
           requests.requested(SafepointAction::ExplicitMinorCollection))
            return CollectionKind::Full;
        return std::nullopt;
    }
}  // namespace cl::gc
