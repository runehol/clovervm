#ifndef CL_GC_TRACING_COLLECTOR_H
#define CL_GC_TRACING_COLLECTOR_H

#include "gc/collection_observer.h"
#include "gc/weak_repair.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace cl::gc
{
    // One tracing/copying phase with fresh per-phase adapter marks. The caller
    // supplies roots and remembered owners,
    // excludes mutator activity/safepoints, and keeps source storage alive.
    // Slot decoding, placement and copying belong to the adapter.
    // Only the first copy of a source schedules its destination for scanning.
    // finish() closes strong
    // tracing and repairs deferred weak units before source reclamation by the
    // caller. All supplied weak units must have unique, non-overlapping repair
    // storage that remains valid through finish(). Allocation failure is fatal:
    // null copies use the adapter's failure handler; escaping native exceptions
    // terminate at noexcept entry points. No C++ exception handling is
    // required.
    template <typename Heap, typename Observer = NoObserver>
    class TracingCollector
    {
        using Object = typename Heap::Object;
        using Slot = typename Heap::Slot;
        using WeakUnit = typename Heap::WeakUnit;

    public:
        explicit TracingCollector(Heap &heap, Observer observer = {}) noexcept
            : heap_(heap), observer_(std::move(observer))
        {
        }

        TracingCollector(const TracingCollector &) = delete;
        TracingCollector &operator=(const TracingCollector &) = delete;

        void add_root(Slot slot) noexcept
        {
            assert(phase_ == Phase::Tracing);
            discover_slot(slot);
        }

        // Scan both kinds of fields without marking or moving the owner.
        void add_remembered_owner(Object *owner) noexcept
        {
            assert(phase_ == Phase::Tracing);
            assert(owner != nullptr && !heap_.is_selected(owner));
            scan(owner);
        }

        void drain() noexcept
        {
            assert(phase_ == Phase::Tracing);
            while(!pending_.empty())
            {
                Object *object = pending_.front();
                pending_.pop_front();
                scan(object);
            }
        }

        // Explicit external weak roots use the same repair protocol as units
        // visited in objects; neither retains its targets.
        void add_weak_root(WeakUnit unit) noexcept
        {
            assert(phase_ == Phase::Tracing);
            repair_early(unit);
        }

        void finish() noexcept
        {
            drain();
            phase_ = Phase::RepairingWeak;
            while(!weak_pending_.empty())
            {
                WeakUnit unit = weak_pending_.front();
                weak_pending_.pop_front();
                [[maybe_unused]] WeakRepairResult result =
                    unit.try_repair([&](Object *target) {
                        return resolve_weak(target, WeakPhase::Late);
                    });
                assert(result == WeakRepairResult::Complete);
            }
            phase_ = Phase::Finished;
        }

    private:
        enum class Phase : uint8_t
        {
            Tracing,
            RepairingWeak,
            Finished,
        };

        enum class WeakPhase : uint8_t
        {
            Early,
            Late,
        };

        WeakResolution<Object> resolve_weak(Object *target, WeakPhase phase)
        {
            assert(target != nullptr);
            if(!heap_.is_selected(target))
            {
                return WeakResolution<Object>::resolved(target);
            }
            if(heap_.is_movable(target))
            {
                if(Object *destination = heap_.forwarded_to(target))
                {
                    return WeakResolution<Object>::resolved(destination);
                }
            }
            else if(heap_.is_alive(target))
            {
                return WeakResolution<Object>::resolved(target);
            }
            return phase == WeakPhase::Early ? WeakResolution<Object>::pending()
                                             : WeakResolution<Object>::dead();
        }

        void repair_early(WeakUnit unit)
        {
            if(unit.try_repair([&](Object *target) {
                   return resolve_weak(target, WeakPhase::Early);
               }) == WeakRepairResult::Pending)
            {
                weak_pending_.push_back(unit);
            }
        }

        void scan(Object *owner)
        {
            observer_.on_scan(owner);
            heap_.visit_strong_slots(owner,
                                     [&](Slot slot) { discover_slot(slot); });
            heap_.visit_weak_units(owner,
                                   [&](WeakUnit unit) { repair_early(unit); });
        }

        void enqueue_once(Object *object)
        {
            if(heap_.try_mark(object))
            {
                pending_.push_back(object);
            }
        }

        void discover_slot(Slot slot)
        {
            if(Object *object = slot.load_pointer())
                discover_pointer(slot, object);
        }

        void discover_pointer(Slot slot, Object *object)
        {
            if(!heap_.is_selected(object))
            {
                return;
            }
            if(heap_.is_movable(object))
            {
                Object *destination = heap_.forwarded_to(object);
                if(destination == nullptr)
                {
                    destination = heap_.copy_object(object);
                    if(destination == nullptr)
                    {
                        heap_.allocation_failure();
                    }
                    observer_.on_copy(object, destination);
                    heap_.install_forwarding(object, destination);
                    heap_.mark_copy(destination);
                    pending_.push_back(destination);
                }
                slot.rewrite_pointer(destination);
                return;
            }
            enqueue_once(object);
        }

        Heap &heap_;
        [[no_unique_address]] Observer observer_;
        std::deque<Object *> pending_;
        std::deque<WeakUnit> weak_pending_;
        Phase phase_ = Phase::Tracing;
    };
}  // namespace cl::gc

#endif  // CL_GC_TRACING_COLLECTOR_H
