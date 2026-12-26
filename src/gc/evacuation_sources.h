#ifndef CL_GC_EVACUATION_SOURCES_H
#define CL_GC_EVACUATION_SOURCES_H

#include "object_model/heap_object.h"

#include <span>
#include <vector>

namespace cl
{
    class BumpSpace;
}  // namespace cl

namespace cl::gc
{
    struct EvacuationSource
    {
        BumpSpace *space;
        // Young or Old. Old includes OldRemembered object headers.
        HeapGenerationState generation;
    };

    // One guard per collection. Keep the selected spaces alive and frozen
    // until the guard clears their flags. Destinations must be disjoint.
    class EvacuationSources
    {
    public:
        explicit EvacuationSources(
            std::span<const EvacuationSource> sources) noexcept;

        ~EvacuationSources();
        EvacuationSources(const EvacuationSources &) = delete;
        EvacuationSources &operator=(const EvacuationSources &) = delete;

        // Requires a valid, non-null object pointer, not an arbitrary address.
        // The owning slab determines membership. Non-moving or
        // inconsistent-generation headers inside those spaces are invariant
        // failures. Forwarded objects remain contained.
        bool contains(const HeapObject *object) const noexcept;

    private:
        std::vector<BumpSpace *> spaces_;
    };
}  // namespace cl::gc

#endif  // CL_GC_EVACUATION_SOURCES_H
