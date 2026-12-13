#ifndef CL_GC_COLLECTION_OBSERVER_H
#define CL_GC_COLLECTION_OBSERVER_H

namespace cl::gc
{
    // Observers may record events but must not mutate the graph or re-enter
    // collection. A scan starts before visiting fields. A successful copy is
    // reported before forwarding the source.
    struct NoObserver
    {
        void on_scan(auto *) const {}
        void on_copy(auto *, auto *) const {}
    };
}  // namespace cl::gc

#endif  // CL_GC_COLLECTION_OBSERVER_H
