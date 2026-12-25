#include "jit/allocation/requirements.h"

#include <cassert>
#include <optional>
#include <utility>

namespace cl::jit::allocation
{
    namespace
    {
        std::optional<LocationRequirement>
        intersect(const AllocationTarget &target,
                  const LocationRequirement &left,
                  const LocationRequirement &right)
        {
            if(std::holds_alternative<AnyLocation>(left))
                return right;
            if(std::holds_alternative<AnyLocation>(right))
                return left;

            const auto *a = std::get_if<FixedLocation>(&left);
            const auto *b = std::get_if<FixedLocation>(&right);
            if(a && b)
            {
                // Both have the bundle's type. Keep the first spelling of
                // the same physical cell, as in Lean.
                if(a->location.aliases(b->location))
                    return left;
                return std::nullopt;
            }
            if(!a && !b)
                return AnyRegister{};

            // AnyRegister excludes fixed ABI registers outside the pool.
            const auto &fixed = a ? *a : *b;
            if(fixed.location.is_register())
            {
                const PhysicalRegister reg = fixed.location.reg();
                if(target.register_class(reg.register_class())
                       .members()
                       .contains(reg))
                    return fixed;
            }
            return std::nullopt;
        }
    }  // namespace

    std::vector<OccurrenceIndex>
    build_next_change(const AllocationTarget &target,
                      std::span<const Occurrence> occurrences)
    {
        assert(std::in_range<OccurrenceIndex>(occurrences.size()));
        const auto n = static_cast<OccurrenceIndex>(occurrences.size());
        std::vector<OccurrenceIndex> next_change(n);
        for(OccurrenceIndex i = n; i-- > 0;)
        {
            const LocationRequirement &r = occurrences[i].requirement;
            OccurrenceIndex j = i + 1;
            while(j < n)
            {
                const auto combined =
                    intersect(target, r, occurrences[j].requirement);
                // A compatible intersection cannot change one fixed location
                // into another, so the variant tag suffices here.
                if(!combined || combined->index() != r.index())
                    break;
                // Everything skipped accepts all locations accepted by r.
                j = next_change[j];
            }
            next_change[i] = j;
        }
        return next_change;
    }
}  // namespace cl::jit::allocation
