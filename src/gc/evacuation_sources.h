#ifndef CL_GC_EVACUATION_SOURCES_H
#define CL_GC_EVACUATION_SOURCES_H

#include "object_model/heap_object.h"

#include <absl/container/flat_hash_map.h>

#include <cstdint>
#include <span>

namespace cl
{
    class BumpHeap;
    class SlabAllocator;
}  // namespace cl

namespace cl::gc
{
    struct EvacuationSource
    {
        BumpHeap *space;
        // Young or Old. Old includes OldRemembered object headers.
        HeapGenerationState generation;
    };

    // Collection-scoped containment index for selected evacuation spaces, not
    // roots. Stop allocation in selected spaces before construction and keep
    // their mappings alive throughout use. Fresh destination spaces must not be
    // selected.
    class EvacuationSources
    {
    public:
        explicit EvacuationSources(
            std::span<const EvacuationSource> sources) noexcept;

        // Requires a valid, non-null object pointer, not an arbitrary address.
        // Membership is determined by mapping ranges. Non-moving or
        // inconsistent-generation headers inside those spaces are invariant
        // failures. Forwarded objects remain contained.
        bool contains(const HeapObject *object) const noexcept;

    private:
        struct PageEntry
        {
            const SlabAllocator *slab;
            HeapGenerationState generation;
        };

        absl::flat_hash_map<uintptr_t, PageEntry> pages_;
    };
}  // namespace cl::gc

#endif  // CL_GC_EVACUATION_SOURCES_H
