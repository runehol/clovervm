#include "gc/remembered_set_verifier.h"

#include "gc/remembered_set.h"
#include "memory/native_layout_registry.h"
#include "runtime/fatal.h"

#include <fmt/format.h>

namespace cl::gc
{
    namespace
    {
        const char *layout_name(HeapObject *object)
        {
            switch(object->native_layout_id())
            {
#define CL_LAYOUT_NAME(type)                                                   \
    case type::native_layout:                                                  \
        return #type
                CL_NATIVE_LAYOUT_REGISTRY(CL_LAYOUT_NAME);
#undef CL_LAYOUT_NAME
                default:
                    return "unknown";
            }
        }
    }  // namespace

    void RememberedSetVerifier::add_remembered_set(const RememberedSet &set)
    {
        set.for_each_owner([&](Object *owner) { remembered_.insert(owner); });
    }

    bool RememberedSetVerifier::try_mark(Object *object)
    {
        if(!visited_.insert(object).second)
            return false;

        if(object->normal_generation_state() ==
               HeapGenerationState::OldRemembered &&
           !remembered_.contains(object))
            fatal(fmt::format(
                "missing remembered entry for {} @ {} (OldRemembered)",
                layout_name(object), fmt::ptr(object)));
        return true;
    }

    void RememberedSetVerifier::check_edge(Object *owner, Object *target,
                                           Edge edge)
    {
        if(target &&
           owner->normal_generation_state() == HeapGenerationState::Old &&
           target->normal_generation_state() == HeapGenerationState::Young)
            fatal(fmt::format(
                "unremembered {} edge from {} @ {} (Old) to {} @ {} (Young)",
                edge == Edge::Strong ? "strong" : "weak", layout_name(owner),
                fmt::ptr(owner), layout_name(target), fmt::ptr(target)));
    }

    void RememberedSetVerifier::verify_weak_references(Object *owner)
    {
        visit_weak_reference_units(owner, [&](cl::WeakRepairUnit unit) {
            // Pending leaves each weak target untouched and unmarked.
            unit.try_repair([&](Object *target) {
                check_edge(owner, target, Edge::Weak);
                return cl::WeakResolution::pending();
            });
        });
    }
}  // namespace cl::gc
