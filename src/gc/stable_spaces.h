#ifndef CL_GC_STABLE_SPACES_H
#define CL_GC_STABLE_SPACES_H

#include "memory/stable_heap.h"

#include <span>
#include <vector>

namespace cl::gc
{
    // Borrows distinct heaps for one collection. Keep the heaps alive and
    // quiescent during visitation and sweep. Newly acquired slabs join the
    // next collection.
    class StableSpaces
    {
    public:
        explicit StableSpaces(std::span<StableHeap *const> heaps);
        ~StableSpaces();

        StableSpaces(const StableSpaces &) = delete;
        StableSpaces &operator=(const StableSpaces &) = delete;

        // Call once after weak repair. Retire must not throw or re-enter
        // the heaps. No slot becomes reusable until all retirements finish.
        template <typename Retire> void sweep(Retire &&retire)
        {
            for(StableHeap *heap: heaps_)
            {
                heap->visit_mutable_slabs([&](SlabAllocator &slab) {
                    if(slab.is_participating_in_collection())
                    {
                        slab.stable_for_each_dead_slot(retire);
                    }
                });
            }
            for(StableHeap *heap: heaps_)
            {
                heap->apply_sweep();
            }
            heaps_.clear();
        }

    private:
        std::vector<StableHeap *> heaps_;
    };
}  // namespace cl::gc

#endif  // CL_GC_STABLE_SPACES_H
