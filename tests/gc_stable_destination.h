#ifndef CL_TESTS_GC_STABLE_DESTINATION_H
#define CL_TESTS_GC_STABLE_DESTINATION_H

#include "memory/stable_heap.h"

#include <absl/cleanup/cleanup.h>

namespace cl::test
{
    // Discard raw copies without native destruction even on early test exit.
    [[nodiscard]] inline auto retire_stable_on_exit(StableHeap &heap)
    {
        return absl::MakeCleanup([&heap] {
            heap.visit_mutable_slabs(
                [](SlabAllocator &slab) { slab.stable_begin_collection(); });
            heap.apply_sweep();
        });
    }
}  // namespace cl::test

#endif  // CL_TESTS_GC_STABLE_DESTINATION_H
