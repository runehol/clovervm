#include "gc/stable_spaces.h"

#include "memory/stable_heap.h"

#include <cassert>

namespace cl::gc
{
    StableSpaces::StableSpaces(std::span<StableHeap *const> heaps)
        : heaps_(heaps.begin(), heaps.end())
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
