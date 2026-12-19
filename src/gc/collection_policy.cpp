#include "gc/collection_policy.h"

namespace cl::gc
{
    CollectionPolicy::CollectionPolicy(SafepointRequests &requests)
        : pressure_(requests, SafepointAction::AllocationPressure)
    {
    }
}  // namespace cl::gc
