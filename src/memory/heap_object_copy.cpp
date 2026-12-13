#include "memory/heap_object_copy.h"

#include "memory/bump_heap.h"
#include "memory/native_layout_descriptor.h"
#include "memory/stable_heap.h"

#include <cassert>
#include <cstring>

namespace cl
{
    namespace
    {
        HeapObject *copy_bytes(auto *destination, const HeapObject *source)
        {
            assert(destination != nullptr);
            assert(source != nullptr);
            assert(!source->is_forwarded());
            NativeLayoutInfo layout = native_layout_info(source);
            char *copy = destination->allocate(layout.allocated_size);
            std::memcpy(copy, source, layout.copy_size);
            return reinterpret_cast<HeapObject *>(copy);
        }
    }  // namespace

    HeapObject *copy_object_bytes(BumpHeap *destination,
                                  const HeapObject *source)
    {
        return copy_bytes(destination, source);
    }

    HeapObject *copy_object_bytes(StableHeap *destination,
                                  const HeapObject *source)
    {
        return copy_bytes(destination, source);
    }
}  // namespace cl
