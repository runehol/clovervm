#include "gc/evacuation_sources.h"

#include "memory/bump_heap.h"
#include "memory/heap_constants.h"
#include "memory/slab_allocator.h"
#include "runtime/fatal.h"

#include <cassert>

namespace cl::gc
{
    namespace
    {
        uintptr_t page_key(const void *address)
        {
            return reinterpret_cast<uintptr_t>(address) >>
                   SlabLookupGranuleShift;
        }
    }  // namespace

    EvacuationSources::EvacuationSources(
        std::span<const EvacuationSource> sources) noexcept
    {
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
            source.space->visit_slabs([&](const SlabAllocator &slab) {
                uintptr_t first_page = page_key(slab.start());
                uintptr_t last_page = page_key(slab.end() - 1);
                PageEntry entry{&slab, source.generation};
                for(uintptr_t page = first_page; page <= last_page; ++page)
                {
                    if(!pages_.emplace(page, entry).second)
                    {
                        fatal("evacuation space mappings overlap");
                    }
                }
            });
        }
    }

    bool EvacuationSources::contains(const HeapObject *object) const noexcept
    {
        assert(object != nullptr);
        auto page = pages_.find(page_key(object));
        if(page == pages_.end())
        {
            return false;
        }
        if(object->is_non_moving())
        {
            fatal("non-moving object in evacuation space storage");
        }
        HeapGenerationState generation = object->generation_state();
        bool matches =
            page->second.generation == HeapGenerationState::Young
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
