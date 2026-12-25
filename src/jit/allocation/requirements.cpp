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

    RequirementSummary summarize(const AllocationTarget &target,
                                 const Bundle &bundle,
                                 const SliceBounds &bounds)
    {
        assert(bounds.begin_idx <= bounds.end_idx &&
               bounds.end_idx <= bundle.occurrences.size());
        if(bounds.begin_idx == bounds.end_idx)
            return LocationRequirement{AnyLocation{}};

        // Each compatible change tightens the summary to exactly the
        // requirement at the new index. Its next_change is ready to use.
        OccurrenceIndex i = bounds.begin_idx;
        while(bundle.next_change[i] < bounds.end_idx)
        {
            const OccurrenceIndex j = bundle.next_change[i];
            if(!intersect(target, bundle.occurrences[i].requirement,
                          bundle.occurrences[j].requirement))
                return Incompatible{j};
            i = j;
        }
        return bundle.occurrences[i].requirement;
    }

    bool accepts(const AllocationTarget &target, AllocationType type,
                 const RequirementSummary &summary, PhysicalLocation location)
    {
        const auto *req = std::get_if<LocationRequirement>(&summary);
        if(!req)
            return false;

        // Only a fixed requirement can select a non-pool ABI register
        // or a reserved stack cell.
        if(const auto *fixed = std::get_if<FixedLocation>(req))
            return fixed->location.aliases(location);
        if(location.is_stack())
            return std::holds_alternative<AnyLocation>(*req) &&
                   location.stack().kind() == StackLocationKind::SpillSlot;
        return target.register_class(register_class(type))
            .members()
            .contains(location.reg());
    }
}  // namespace cl::jit::allocation
