#ifndef CL_GC_CONFIG_H
#define CL_GC_CONFIG_H

#include "build_config.h"
#include "memory/stable_heap.h"
#include "memory/thread_local_heap.h"

#include <type_traits>

namespace cl
{
    inline constexpr bool UseTracingGC = CLOVER_USE_TRACING_GC != 0;

    using ManagedHeap =
        std::conditional_t<UseTracingGC, StableHeap, ThreadLocalHeap>;
}  // namespace cl

#endif  // CL_GC_CONFIG_H
