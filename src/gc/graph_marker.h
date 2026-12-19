#ifndef CL_GC_GRAPH_MARKER_H
#define CL_GC_GRAPH_MARKER_H

#include "gc/collection_observer.h"

#include <deque>
#include <utility>

namespace cl::gc
{
    // The adapter selects which reference edges define this traversal.
    // One mark phase: use a fresh adapter, add all roots, then drain once.
    // Roots and objects are borrowed; the caller must exclude graph mutation,
    // reclamation and safepoints for the entire phase. Native scratch failure
    // requires discarding both this worklist and the adapter's partial marks.
    template <typename Heap, typename Observer = NoObserver> class GraphMarker
    {
        using Object = typename Heap::Object;
        using Slot = typename Heap::Slot;

    public:
        explicit GraphMarker(Heap &heap, Observer observer = {})
            : heap_(heap), observer_(std::move(observer))
        {
        }

        void add_root(Slot slot) { discover(slot.load_pointer()); }
        void add_root_object(Object *object) { discover(object); }

        void drain()
        {
            while(!pending_.empty())
            {
                Object *object = pending_.front();
                pending_.pop_front();
                observer_.on_scan(object);
                heap_.visit_reference_slots(
                    object, [&](Slot slot) { discover(slot.load_pointer()); });
            }
        }

    private:
        void discover(Object *object)
        {
            if(object != nullptr && heap_.try_mark(object))
            {
                pending_.push_back(object);
            }
        }

        Heap &heap_;
        [[no_unique_address]] Observer observer_;
        std::deque<Object *> pending_;
    };
}  // namespace cl::gc

#endif  // CL_GC_GRAPH_MARKER_H
