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
            if(left.kind() == LocationRequirement::Kind::AnyLocation)
                return right;
            if(right.kind() == LocationRequirement::Kind::AnyLocation)
                return left;

            const auto *a = left.fixed_location_if();
            const auto *b = right.fixed_location_if();
            if(a && b)
            {
                // Both have the bundle's type. Keep the first spelling of
                // the same physical cell, as in Lean.
                if(a->aliases(*b))
                    return left;
                return std::nullopt;
            }
            if(!a && !b)
                return LocationRequirement::any_register();

            // AnyRegister excludes fixed ABI registers outside the pool.
            const auto &fixed = a ? *a : *b;
            if(fixed.is_register())
            {
                const PhysicalRegister reg = fixed.reg();
                if(target.register_class(reg.register_class())
                       .members()
                       .contains(reg))
                    return LocationRequirement::fixed(fixed);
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
                // into another, so the kind suffices here.
                if(!combined || combined->kind() != r.kind())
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
            return LocationRequirement::any_location();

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
        // Preferences affect occurrence weights only.
        const auto &requirement = bundle.occurrences[i].requirement;
        if(requirement.kind() == LocationRequirement::Kind::AnyLocation)
            return LocationRequirement::any_location();
        return requirement;
    }

    bool accepts(const AllocationTarget &target, AllocationType type,
                 const RequirementSummary &summary, PhysicalLocation location)
    {
        const auto *req = std::get_if<LocationRequirement>(&summary);
        if(!req)
            return false;

        // Only a fixed requirement can select a non-pool ABI register
        // or a reserved stack cell.
        if(const auto *fixed = req->fixed_location_if())
            return fixed->aliases(location);
        if(location.is_stack())
            return req->kind() == LocationRequirement::Kind::AnyLocation &&
                   location.stack().kind() == StackLocationKind::SpillSlot;
        return target.register_class(register_class(type))
            .members()
            .contains(location.reg());
    }
}  // namespace cl::jit::allocation
