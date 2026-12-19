#include "gc/evacuation_destinations.h"

#include "memory/bump_heap.h"
#include "memory/heap_object_copy.h"
#include "object_model/heap_object.h"

#include <cassert>

namespace cl::gc
{
    HeapObject *
    EvacuationDestinations::copy_to_old(const HeapObject *source) noexcept
    {
        assert(source != nullptr && !source->is_non_moving());
        bool promoted = promoted_bytes_ && source->generation_state() ==
                                               HeapGenerationState::Young;
        size_t before = promoted ? old_.bytes_used() : 0;
        HeapObject *copy = copy_object_bytes(&old_, source);
        // The cursor delta includes padding and any uncopied object tail.
        if(promoted)
            *promoted_bytes_ += old_.bytes_used() - before;
        copy->set_generation_state(HeapGenerationState::Old);
        return copy;
    }

    HeapObject *
    EvacuationDestinations::copy_to_stable(const HeapObject *source) noexcept
    {
        assert(source != nullptr && !source->is_non_moving());
        HeapObject *copy = copy_object_bytes(&stable_, source);
        copy->set_generation_state(HeapGenerationState::Old);
        copy->make_non_moving();
        return copy;
    }
}  // namespace cl::gc
