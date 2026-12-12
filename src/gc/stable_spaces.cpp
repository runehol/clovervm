#include "gc/stable_spaces.h"

#include <cassert>
#include <utility>

namespace cl::gc
{
    StableSpaces::StableSpaces(std::vector<StableHeap *> heaps)
        : heaps_(std::move(heaps))
    {
        for(StableHeap *heap: heaps_)
        {
            assert(heap != nullptr);
            heap->visit_mutable_slabs(
                [](SlabAllocator &slab) { slab.stable_begin_collection(); });
        }
    }

    StableSpaces::~StableSpaces()
    {
        for(StableHeap *heap: heaps_)
        {
            heap->visit_mutable_slabs([](SlabAllocator &slab) {
                if(slab.is_participating_in_collection())
                {
                    slab.stable_end_collection();
                }
            });
        }
    }
}  // namespace cl::gc
