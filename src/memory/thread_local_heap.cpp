#include "memory/thread_local_heap.h"

#include "memory/slab_address_registry.h"
#include "runtime/fatal.h"

#include <algorithm>
#include <iterator>

namespace cl
{
    ThreadLocalHeap::ThreadLocalHeap(GlobalHeap *_global_heap,
                                     SlabAddressRegistry *_slab_registry,
                                     bool *_safepoint_requested_ptr)
        : global_heap(_global_heap), slab_registry(_slab_registry),
          safepoint_requested_ptr(_safepoint_requested_ptr),
          local_allocator(acquire_slab())
    {
        add_active_allocator_pin(local_allocator);
        remember_ordinary_epoch_slab(local_allocator);
    }

    ThreadLocalHeap::~ThreadLocalHeap()
    {
        drop_active_allocator_pin(local_allocator);
        drop_epoch_discovery_pins_and_release_slabs();
    }

    SlabAllocator *ThreadLocalHeap::acquire_slab()
    {
        SlabAllocator *slab = global_heap->acquire_slab();
        initialize_slab(*slab);
        return slab;
    }

    void ThreadLocalHeap::initialize_slab(SlabAllocator &slab)
    {
        assert(slab_registry != nullptr);
        slab.initialize(SlabMode::TrackedBump, global_heap->slab_offset());
        slab_registry->register_slab(slab);
    }

    void ThreadLocalHeap::release_slab_if_empty(GlobalHeap *heap,
                                                SlabAddressRegistry *registry,
                                                SlabAllocator *slab)
    {
        if(slab->tracked_bump_has_reclaim_blockers())
        {
            return;
        }

        registry->unregister_slab(*slab);
        slab->tracked_bump_deinitialize();
        heap->return_empty_slab(slab);
    }

    HeapAllocation ThreadLocalHeap::allocate_large_object(size_t n_bytes)
    {
        size_t padding = (size_t(0) - n_bytes) & (value_ptr_granularity - 1);
        size_t aligned_size = n_bytes + padding;
        size_t offset = global_heap->slab_offset();
        if(unlikely(aligned_size < n_bytes || aligned_size > SIZE_MAX - offset))
        {
            fatal("large allocation size overflow");
        }

        SlabAllocator *slab = global_heap->acquire_slab(offset + aligned_size);
        initialize_slab(*slab);
        char *memory = slab->tracked_bump_allocate(n_bytes);
        assert(memory != nullptr);
        return {memory, slab};
    }

    HeapAllocation ThreadLocalHeap::allocate_slow(size_t n_bytes)
    {
        if(n_bytes >= LargeAllocationSize)
        {
            HeapAllocation allocation = allocate_large_object(n_bytes);
            remember_dedicated_epoch_slab(allocation.slab, n_bytes);
            request_reclamation_if_policy_triggers();
            return allocation;
        }

        SlabAllocator *old_allocator = local_allocator;
        SlabAllocator *new_allocator = acquire_slab();
        local_allocator = new_allocator;
        add_active_allocator_pin(local_allocator);
        remember_ordinary_epoch_slab(local_allocator);
        ++ordinary_inactive_slabs_since_reclamation;
        drop_active_allocator_pin(old_allocator);
        request_reclamation_if_policy_triggers();
        char *memory = local_allocator->tracked_bump_allocate(n_bytes);
        assert(memory != nullptr);
        return {memory, local_allocator};
    }

    void ThreadLocalHeap::switch_to_new_slabs()
    {
        SlabAllocator *old_allocator = local_allocator;
        local_allocator = acquire_slab();
        add_active_allocator_pin(local_allocator);
        remember_ordinary_epoch_slab(local_allocator);
        ++ordinary_inactive_slabs_since_reclamation;
        drop_active_allocator_pin(old_allocator);
    }

    void ThreadLocalHeap::adopt_epoch_state_from(ThreadLocalHeap &child)
    {
        assert(this != &child);
        assert(global_heap == child.global_heap);
        assert(slab_registry == child.slab_registry);
#ifndef NDEBUG
        for(SlabAllocator *allocator: child.epoch_slabs_since_reclamation)
        {
            assert(!owns_epoch_slab(allocator));
        }
#endif

        epoch_slabs_since_reclamation.insert(
            epoch_slabs_since_reclamation.end(),
            std::make_move_iterator(
                child.epoch_slabs_since_reclamation.begin()),
            std::make_move_iterator(child.epoch_slabs_since_reclamation.end()));
        ordinary_inactive_slabs_since_reclamation +=
            child.ordinary_inactive_slabs_since_reclamation;
        dedicated_large_bytes_since_reclamation +=
            child.dedicated_large_bytes_since_reclamation;

        child.epoch_slabs_since_reclamation.clear();
        child.ordinary_inactive_slabs_since_reclamation = 0;
        child.dedicated_large_bytes_since_reclamation = 0;
    }

    std::vector<SlabAllocator *> ThreadLocalHeap::finish_reclamation_epoch()
    {
        std::vector<SlabAllocator *> finished_epoch =
            std::move(epoch_slabs_since_reclamation);
        ordinary_inactive_slabs_since_reclamation = 0;
        dedicated_large_bytes_since_reclamation = 0;
        remember_ordinary_epoch_slab(local_allocator);
        return finished_epoch;
    }

    void ThreadLocalHeap::remember_epoch_slab(SlabAllocator *allocator)
    {
        assert(std::find(epoch_slabs_since_reclamation.begin(),
                         epoch_slabs_since_reclamation.end(),
                         allocator) == epoch_slabs_since_reclamation.end());
        allocator->tracked_bump_add_epoch_discovery_pin();
        epoch_slabs_since_reclamation.push_back(allocator);
    }

    void ThreadLocalHeap::remember_ordinary_epoch_slab(SlabAllocator *allocator)
    {
        remember_epoch_slab(allocator);
    }

    void
    ThreadLocalHeap::remember_dedicated_epoch_slab(SlabAllocator *allocator,
                                                   size_t n_bytes)
    {
        remember_epoch_slab(allocator);
        dedicated_large_bytes_since_reclamation += n_bytes;
    }

    void ThreadLocalHeap::request_reclamation_if_policy_triggers()
    {
        if(safepoint_requested_ptr == nullptr)
        {
            return;
        }
        if(inactive_epoch_slab_count() >
               ReclamationPolicyInactiveEpochSlabLimit ||
           dedicated_large_bytes_since_reclamation >
               ReclamationPolicyDedicatedLargeBytesLimit)
        {
            *safepoint_requested_ptr = true;
        }
    }

    void ThreadLocalHeap::drop_epoch_discovery_pins_and_release_slabs()
    {
        for(SlabAllocator *allocator: epoch_slabs_since_reclamation)
        {
            allocator->tracked_bump_drop_epoch_discovery_pin();
        }
        for(SlabAllocator *allocator: epoch_slabs_since_reclamation)
        {
            release_slab_if_empty(global_heap, slab_registry, allocator);
        }
    }

    bool ThreadLocalHeap::owns_epoch_slab(SlabAllocator *allocator) const
    {
        return std::find(epoch_slabs_since_reclamation.begin(),
                         epoch_slabs_since_reclamation.end(),
                         allocator) != epoch_slabs_since_reclamation.end();
    }
}  // namespace cl
