#include "gc/evacuation_sources.h"

#include "memory/bump_heap.h"
#include "memory/slab_allocator.h"
#include "runtime/fatal.h"

#include <cassert>

namespace cl::gc
{
    EvacuationSources::EvacuationSources(
        std::span<const EvacuationSource> sources) noexcept
    {
        spaces_.reserve(sources.size());
        for(const EvacuationSource &source: sources)
        {
            if(source.space == nullptr)
            {
                fatal("evacuation space must not be null");
            }
            if(source.generation != HeapGenerationState::Young &&
               source.generation != HeapGenerationState::Old)
            {
                fatal("evacuation space generation must be Young or Old");
            }
            auto kind = source.generation == HeapGenerationState::Young
                            ? EvacuationSourceKind::Young
                            : EvacuationSourceKind::Old;
            spaces_.push_back(source.space);
            source.space->visit_slabs(
                [kind](SlabAllocator &slab) { slab.begin_evacuation(kind); });
        }
    }

    EvacuationSources::~EvacuationSources()
    {
        for(BumpSpace *space: spaces_)
            space->visit_slabs(
                [](SlabAllocator &slab) { slab.end_evacuation(); });
    }

    bool EvacuationSources::contains(const HeapObject *object) const noexcept
    {
        assert(object != nullptr);
        auto kind = SlabAllocator::from_object(object)->evacuation_source();
        if(kind == EvacuationSourceKind::None)
        {
            return false;
        }
        if(object->is_non_moving())
        {
            fatal("non-moving object in evacuation space storage");
        }
        HeapGenerationState generation = object->generation_state();
        bool matches =
            kind == EvacuationSourceKind::Young
                ? generation == HeapGenerationState::Young
                : generation == HeapGenerationState::Old ||
                      generation == HeapGenerationState::OldRemembered;
        if(!matches)
        {
            fatal("object generation does not match evacuation space storage");
        }
        return true;
    }
}  // namespace cl::gc
