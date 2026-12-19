#ifndef CL_GC_COLLECTION_STATISTICS_H
#define CL_GC_COLLECTION_STATISTICS_H

#include "memory/safepoint_requests.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace cl::gc
{
    struct CollectionSample
    {
        CollectionKind kind;
        uint64_t young_allocated_bytes = 0;
        uint64_t stable_allocated_bytes = 0;
        uint64_t promoted_bytes = 0;
        uint64_t old_copied_bytes = 0;
        uint64_t old_bytes_after = 0;
        uint64_t stable_bytes_after = 0;
        std::chrono::nanoseconds mutator_duration{};
        std::chrono::nanoseconds collection_duration{};
    };

    // Occupancy is a snapshot. Only interval measurements accumulate.
    struct CollectionTotals
    {
        uint64_t count = 0;
        uint64_t young_allocated_bytes = 0;
        uint64_t stable_allocated_bytes = 0;
        uint64_t promoted_bytes = 0;
        uint64_t old_copied_bytes = 0;
        std::chrono::nanoseconds mutator_duration{};
        std::chrono::nanoseconds collection_duration{};

        void add(const CollectionSample &sample)
        {
            ++count;
            young_allocated_bytes += sample.young_allocated_bytes;
            stable_allocated_bytes += sample.stable_allocated_bytes;
            promoted_bytes += sample.promoted_bytes;
            old_copied_bytes += sample.old_copied_bytes;
            mutator_duration += sample.mutator_duration;
            collection_duration += sample.collection_duration;
        }
    };

    struct CollectionStatistics
    {
        CollectionTotals total;
        CollectionTotals minor;
        CollectionTotals full;
        std::optional<CollectionSample> latest;

        void record(const CollectionSample &sample)
        {
            total.add(sample);
            auto &by_kind = sample.kind == CollectionKind::Minor ? minor : full;
            by_kind.add(sample);
            latest = sample;
        }
    };
}  // namespace cl::gc

#endif  // CL_GC_COLLECTION_STATISTICS_H
