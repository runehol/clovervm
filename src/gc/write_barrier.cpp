#include "gc/write_barrier.h"

#if CLOVERVM_ENABLE_GENERATIONAL_GC
#include "runtime/thread_state.h"

namespace cl::barrier_detail
{
    void remember(ThreadState *thread, HeapObject *owner) noexcept
    {
        assert(thread);
        thread->remembered_set().record_unremembered_owner(owner);
    }
}  // namespace cl::barrier_detail
#endif

#ifndef NDEBUG
#include "memory/native_layout_descriptor.h"

#include <cstdint>

namespace cl::barrier_detail
{
    bool contains(const HeapObject *owner, const void *member, size_t size)
    {
        if(!owner || !member)
            return false;

        // During construction only the header is guaranteed initialized.
        // A custom size callback could read uninitialized payload fields.
        const auto &layout =
            native_layout_descriptor_for(owner->native_layout_id()).object_size;
        if(layout.kind != ObjectSizeKind::StaticSize ||
           size > layout.static_size_in_bytes)
            return false;

        auto base = reinterpret_cast<uintptr_t>(owner);
        auto address = reinterpret_cast<uintptr_t>(member);
        return address >= base &&
               address - base <= layout.static_size_in_bytes - size;
    }
}  // namespace cl::barrier_detail
#endif
