#include "memory/heap_object_copy.h"

#include "memory/bump_heap.h"
#include "memory/native_layout_descriptor.h"
#include "memory/stable_heap.h"

#include "object_model/heap_ptr.h"
#include <cassert>
#include <cstring>
#include <type_traits>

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
            char *copy;
            if constexpr(std::is_same_v<decltype(destination), StableHeap *>)
                copy = heap_ptr_has_value_identity(source)
                           ? destination->allocate_value_identity(
                                 layout.allocated_size)
                           : destination->allocate(layout.allocated_size);
            else
                copy = destination->allocate(layout.allocated_size);
            assert((reinterpret_cast<uintptr_t>(copy) & value_ptr_mask) ==
                   (reinterpret_cast<uintptr_t>(source) & value_ptr_mask));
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
