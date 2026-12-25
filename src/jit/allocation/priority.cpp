#include "jit/allocation/priority.h"

#include <algorithm>
#include <cassert>
#include <variant>

namespace cl::jit::allocation
{
    namespace
    {
        EvictionRank eviction_rank(const Bundle &bundle,
                                   const SliceBounds &bounds, bool splittable)
        {
            using enum EvictionRank;
            if(splittable || bounds.begin_idx == bounds.end_idx)
                return Flexible;

            assert(bounds.end_idx == bounds.begin_idx + 1);
            const Occurrence &o = bundle.occurrences[bounds.begin_idx];
            if(o.requirement.kind() == LocationRequirement::Kind::FixedLocation)
                return UnsplittableFixed;
            if(o.requirement.kind() == LocationRequirement::Kind::AnyLocation)
                return Flexible;

            const Interval interval = o.minimum_coverage();
            return interval.stop - interval.start == 2
                       ? UnsplittableFullInstruction
                       : UnsplittableHalfInstruction;
        }
    }  // namespace

    EvictionWeight eviction_weight(RegisterBenefit benefit, Position length)
    {
        assert(length > 0);
        // The scaled numerator can overflow even when the quotient fits.
        using Wide = unsigned __int128;
        const Wide scaled = Wide{benefit} * 1024;
        return static_cast<EvictionWeight>(
            std::min<Wide>(scaled / length, UINT64_MAX));
    }

    EvictionPriority compute_eviction_priority(const Bundle &bundle,
                                               const SliceBounds &bounds,
                                               const SliceCoverage &coverage,
                                               bool splittable)
    {
        const EvictionRank rank = eviction_rank(bundle, bounds, splittable);
        if(rank != EvictionRank::Flexible)
            return {rank, 0};

        const RegisterBenefit benefit = register_benefit(bundle, bounds);
        return {rank, eviction_weight(benefit, coverage.length(bundle))};
    }
}  // namespace cl::jit::allocation
