#ifndef CL_PLATFORM_VIRTUAL_MEMORY_H
#define CL_PLATFORM_VIRTUAL_MEMORY_H

#include <cstddef>

namespace cl::platform
{
    // Private, zero-filled, read/write storage. Alignment must be a power
    // of two. Returns nullptr for zero size or allocation failure.
    [[nodiscard]] void *allocate_virtual_memory(size_t size, size_t alignment);

    // Release the entire mapping with the original address and requested size.
    void deallocate_virtual_memory(void *base, size_t size);
}  // namespace cl::platform

#endif  // CL_PLATFORM_VIRTUAL_MEMORY_H
