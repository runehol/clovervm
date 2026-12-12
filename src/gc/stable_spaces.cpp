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
            heap->visit_mutable_slabs([&](SlabAllocator &slab) {
                entries_.push_back({&slab, slab.stable_all_free_bitmap()});
            });
        }

        // Publish pointers only after the vector has stopped growing.
        for(Entry &entry: entries_)
        {
            entry.slab->attach_collection_data(&entry.free_slots);
        }
    }

    StableSpaces::~StableSpaces()
    {
        for(Entry &entry: entries_)
        {
            assert(free_bitmap(*entry.slab) == &entry.free_slots);
            entry.slab->detach_collection_data();
        }
    }
}  // namespace cl::gc
