#ifndef CL_TESTS_GC_STABLE_DESTINATION_H
#define CL_TESTS_GC_STABLE_DESTINATION_H

#include "memory/stable_heap.h"

#include <absl/cleanup/cleanup.h>

namespace cl::test
{
    // Raw fixture copies never acquired RC ownership. Retire all remaining
    // storage without releasing copied members, even on an early test exit.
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
