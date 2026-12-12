#ifndef CL_GC_CLOVER_HEAP_ADAPTER_H
#define CL_GC_CLOVER_HEAP_ADAPTER_H

#include "gc/evacuation_destinations.h"
#include "gc/evacuation_sources.h"
#include "memory/gc_config.h"
#include "memory/heap_reference_slot.h"
#include "memory/native_layout_descriptor.h"
#include "memory/slab_allocator.h"
#include "object_model/class_object.h"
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

    // Stable slots retire in slab order. Destructors cannot rely on other
    // managed objects still being alive. Skip the RC edge-release pass.
    inline void destroy_stable_object(char *slot)
    {
        auto *object = reinterpret_cast<HeapObject *>(slot);
        const auto &release =
            native_layout_descriptor_for(object->native_layout_id()).release;
        if(release.destroy)
            release.destroy(object);
    }

    enum class CopyDestination
    {
        Old,
        Stable
    };

    // Borrow the selected spaces and any placement callable for one collection.
    // Full tracing selects stable spaces, even when empty. Young evacuation
    // supplies only evacuation sources and destinations.
    class CloverHeapAdapter
    {
    public:
        using Object = HeapObject;
        using Slot = HeapReferenceSlot;
        using WeakUnit = cl::WeakRepairUnit;

        using CopyPlacement = absl::FunctionRef<CopyDestination(Object *)>;

        struct Evacuation
        {
            const EvacuationSources &sources;
            EvacuationDestinations &destinations;
            CopyPlacement placement;
        };

        explicit CloverHeapAdapter(
            const StableSpaces *stable,
            std::optional<Evacuation> evacuation = std::nullopt) noexcept
            : stable_(stable), evacuation_(evacuation)
        {
            assert(stable_ || evacuation_);
        }

        bool is_selected(Object *object) const
        {
            if(heap_ptr_is_interned(object))
            {
                return stable_ != nullptr;
            }
            return selected_slab(object) != nullptr ||
                   (evacuation_ && evacuation_->sources.contains(object));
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
                case CopyDestination::Old:
                    return evacuation_->destinations.copy_to_old(source);
                case CopyDestination::Stable:
                    return evacuation_->destinations.copy_to_stable(source);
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
            if(heap_ptr_is_interned(object))
            {
                return visited_immortals_.insert(object).second;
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
            assert(is_selected(object) && !is_movable(object));
            return heap_ptr_is_interned(object) || is_marked(object);
        }

        bool is_marked(Object *object) const
        {
            if(object == nullptr)
            {
                return false;
            }
            if(heap_ptr_is_interned(object))
            {
                return visited_immortals_.contains(object);
            }
            auto *slab = selected_slab(object);
            return slab && slab->stable_is_marked(
                               reinterpret_cast<const char *>(object));
        }

        template <typename Visitor>
        void visit_strong_slots(Object *object, Visitor &&visitor)
        {
            assert(!object->is_forwarded());
            // Drop stale dependencies before tracing the backing array.
            // Inline caches trace their own guards independently.
            if(UseTracingGC && !evacuation_ &&
               object->native_layout_id() == NativeLayoutId::ClassObject)
                static_cast<ClassObject *>(object)
                    ->compact_attached_validity_cells();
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
        SlabAllocator *selected_slab(Object *object) const
        {
            if(!stable_ || !object->is_non_moving())
            {
                return nullptr;
            }
            auto *slab = SlabAllocator::from_object(object);
            return slab->is_participating_in_collection() ? slab : nullptr;
        }

        const StableSpaces *stable_;
        std::optional<Evacuation> evacuation_;
        absl::flat_hash_set<Object *> visited_immortals_;
    };
}  // namespace cl::gc

#endif  // CL_GC_CLOVER_HEAP_ADAPTER_H
