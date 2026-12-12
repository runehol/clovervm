#ifndef CL_GC_CLOVER_HEAP_ADAPTER_H
#define CL_GC_CLOVER_HEAP_ADAPTER_H

#include "gc/evacuation_destinations.h"
#include "gc/evacuation_spaces.h"
#include "memory/heap_reference_slot.h"
#include "memory/native_layout_descriptor.h"
#include "memory/slab_allocator.h"
#include "object_model/heap_ptr.h"
#include "runtime/fatal.h"

#include <absl/container/flat_hash_set.h>
#include <absl/functional/function_ref.h>

#include <cassert>
#include <functional>
#include <optional>
#include <utility>

namespace cl::gc
{
    class StableSpaces;

    enum class Destination
    {
        Old,
        NonMoving
    };

    // One adapter per collection. Read-only traces keep all marks local.
    // Evacuation borrows its spaces, destinations and placement callable
    // through finish(). Supply StableSpaces for a full collection, including
    // when the stable heaps are empty. Its slabs own the sweep marks.
    class CloverHeapAdapter
    {
    public:
        using Object = HeapObject;
        using Slot = HeapReferenceSlot;
        using WeakUnit = cl::WeakRepairUnit;

        using Placement = absl::FunctionRef<Destination(Object *)>;

        CloverHeapAdapter() = default;

        CloverHeapAdapter(const EvacuationSpaces &inputs,
                          EvacuationDestinations &destinations,
                          Placement placement,
                          const StableSpaces *stable = nullptr) noexcept
            : evacuation_(Copying{inputs, destinations, placement, stable})
        {
        }

        bool is_collected(Object *object) const
        {
            assert(evacuation_);
            if(heap_ptr_is_interned(object))
            {
                return evacuation_->stable != nullptr;
            }
            return selected_slab(object) != nullptr ||
                   evacuation_->inputs.contains(object);
        }

        bool is_movable(Object *object) const
        {
            return !object->is_non_moving();
        }

        Object *forwarded_to(Object *object) const
        {
            return object->is_forwarded() ? object->forwarding_target()
                                          : nullptr;
        }

        Object *copy_object(Object *source)
        {
            assert(evacuation_);
            switch(evacuation_->placement(source))
            {
                case Destination::Old:
                    return evacuation_->destinations.copy_to_old(source);
                case Destination::NonMoving:
                    return evacuation_->destinations.copy_to_non_moving(source);
            }
            fatal("invalid evacuation destination");
        }

        void install_forwarding(Object *source, Object *destination)
        {
            source->install_forwarding_target(destination);
        }

        [[noreturn]] void allocation_failure() const
        {
            fatal("evacuation allocation failed");
        }

        void mark_copy(Object *object)
        {
            // Forwarding schedules the scan. Only a slot in this sweep
            // needs a mark to survive bitmap publication.
            if(auto *slab = selected_slab(object))
            {
                [[maybe_unused]] bool first = slab->stable_try_mark(
                    reinterpret_cast<const char *>(object));
                assert(first);
            }
        }

        bool try_mark(Object *object)
        {
            assert(object != nullptr);
            if(!evacuation_ || heap_ptr_is_interned(object))
            {
                return marked_.insert(object).second;
            }
            auto *slab = selected_slab(object);
            assert(slab != nullptr);
            return slab->stable_try_mark(
                reinterpret_cast<const char *>(object));
        }

        // Weak resolution of selected non-moving targets. An immortal
        // survives even if no strong path has scheduled it for scanning.
        bool is_alive(Object *object) const
        {
            assert(is_collected(object) && !is_movable(object));
            return heap_ptr_is_interned(object) || is_marked(object);
        }

        bool is_marked(Object *object) const
        {
            if(auto *slab = selected_slab(object))
            {
                return slab->stable_is_marked(
                    reinterpret_cast<const char *>(object));
            }
            return marked_.contains(object);
        }

        template <typename Visitor>
        void visit_strong_slots(Object *object, Visitor &&visitor)
        {
            assert(!object->is_forwarded());
            cl::visit_strong_reference_slots(object,
                                             std::forward<Visitor>(visitor));
        }

        template <typename Visitor>
        void visit_weak_units(Object *object, Visitor &&visitor)
        {
            assert(!object->is_forwarded());
            cl::visit_weak_reference_units(
                object, [&](WeakUnit unit) { std::invoke(visitor, unit); });
        }

    private:
        struct Copying
        {
            const EvacuationSpaces &inputs;
            EvacuationDestinations &destinations;
            Placement placement;
            const StableSpaces *stable;
        };

        SlabAllocator *selected_slab(Object *object) const
        {
            if(!evacuation_ || !evacuation_->stable || !object->is_non_moving())
            {
                return nullptr;
            }
            auto *slab = SlabAllocator::from_object(object);
            return slab->is_participating_in_collection() ? slab : nullptr;
        }

        std::optional<Copying> evacuation_;
        // During evacuation only immortal owners need a side set.
        absl::flat_hash_set<Object *> marked_;
    };
}  // namespace cl::gc

#endif  // CL_GC_CLOVER_HEAP_ADAPTER_H
