#ifndef CL_TESTS_GC_STABLE_DESTINATION_H
#define CL_TESTS_GC_STABLE_DESTINATION_H

#include "memory/stable_heap.h"

#include <absl/cleanup/cleanup.h>
#include <functional>

namespace cl::test
{
    // Raw fixture copies never acquired RC ownership. Retire all remaining
    // storage without releasing copied members, even on an early test exit.
    [[nodiscard]] inline auto retire_stable_on_exit(StableHeap &heap)
    {
        return absl::MakeCleanup([&heap] {
            SlabBitmap free_slots;
            heap.apply_sweep([&](const SlabAllocator &slab) {
                free_slots = slab.stable_all_free_bitmap();
                return std::cref(free_slots);
            });
        });
    }
}  // namespace cl::test

#endif  // CL_TESTS_GC_STABLE_DESTINATION_H
