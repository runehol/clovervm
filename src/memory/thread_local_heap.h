#ifndef CL_THREAD_LOCAL_HEAP_H
#define CL_THREAD_LOCAL_HEAP_H

#include "memory/global_heap.h"
#include "memory/heap_construction.h"
#include "object_model/value.h"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <type_traits>
#include <utility>
#include <vector>

namespace cl
{
    class SlabAddressRegistry;

    /* thread local heap, for fast lockless allocation in the common case */
    class ThreadLocalHeap
    {
    public:
        static constexpr uint64_t ReclamationPolicyInactiveEpochSlabLimit = 8;
        static constexpr uint64_t ReclamationPolicyDedicatedLargeBytesLimit =
            DefaultSlabSize;

        ThreadLocalHeap(GlobalHeap *_global_heap,
                        SlabAddressRegistry *_slab_registry,
                        size_t _slab_offset,
                        bool *_safepoint_requested_ptr = nullptr);
        ~ThreadLocalHeap();

        // allocation fast path
        HeapAllocation allocate(size_t n_bytes)
        {
            if(likely(n_bytes < LargeAllocationSize))
            {
                char *result = local_allocator->tracked_bump_allocate(n_bytes);
                if(likely(result != nullptr))
                {
                    return {result, local_allocator};
                }
            }

            return allocate_slow(n_bytes);
        }

        void switch_to_new_slabs();
        void adopt_epoch_state_from(ThreadLocalHeap &child);
        template <typename Fn> void for_each_epoch_slab(Fn &&fn) const
        {
            for(SlabAllocator *allocator: epoch_slabs_since_reclamation)
            {
                fn(allocator);
            }
        }
        [[nodiscard]] std::vector<SlabAllocator *> finish_reclamation_epoch();
        static void release_slab_if_empty(GlobalHeap *heap,
                                          SlabAddressRegistry *registry,
                                          SlabAllocator *slab);
        size_t epoch_slab_count() const
        {
            return epoch_slabs_since_reclamation.size();
        }
        uint64_t ordinary_inactive_slabs_since_reclamation_count() const
        {
            return ordinary_inactive_slabs_since_reclamation;
        }
        uint64_t dedicated_large_bytes_since_reclamation_count() const
        {
            return dedicated_large_bytes_since_reclamation;
        }
        uint64_t inactive_epoch_slab_count() const
        {
            assert(epoch_slabs_since_reclamation.size() >=
                   current_active_slab_count());
            return epoch_slabs_since_reclamation.size() -
                   current_active_slab_count();
        }

        template <typename T, InitialMobilityPolicy policy, typename... Args>
        T *make(Args &&...args)
        {
            static_assert(std::is_base_of_v<HeapObject, T>);
            static_assert(HasNativeObjectSize<T>::value);
            assert(policy == initial_mobility_policy());
            return construct_object<T, policy>(this,
                                               std::forward<Args>(args)...);
        }

    private:
        InitialMobilityPolicy initial_mobility_policy() const
        {
            return slab_offset == value_interned_ptr_tag
                       ? InitialMobilityPolicy::NonMoving
                       : InitialMobilityPolicy::Movable;
        }
        NOINLINE HeapAllocation allocate_slow(size_t n_bytes);
        HeapAllocation allocate_large_object(size_t n_bytes);
        SlabAllocator *acquire_slab();
        void initialize_slab(SlabAllocator &slab);
        void add_active_allocator_pin(SlabAllocator *allocator)
        {
            allocator->tracked_bump_add_active_allocator_pin();
        }
        void drop_active_allocator_pin(SlabAllocator *allocator)
        {
            allocator->tracked_bump_drop_active_allocator_pin();
        }
        void remember_epoch_slab(SlabAllocator *allocator);
        void remember_ordinary_epoch_slab(SlabAllocator *allocator);
        void remember_dedicated_epoch_slab(SlabAllocator *allocator,
                                           size_t n_bytes);
        void request_reclamation_if_policy_triggers();
        uint64_t current_active_slab_count() const
        {
            return local_allocator == nullptr ? 0 : 1;
        }
        void drop_epoch_discovery_pins_and_release_slabs();
        bool owns_epoch_slab(SlabAllocator *allocator) const;

        GlobalHeap *global_heap;
        SlabAddressRegistry *slab_registry;
        size_t slab_offset;
        bool *safepoint_requested_ptr;
        SlabAllocator *local_allocator;
        std::vector<SlabAllocator *> epoch_slabs_since_reclamation;
        uint64_t ordinary_inactive_slabs_since_reclamation = 0;
        uint64_t dedicated_large_bytes_since_reclamation = 0;
    };
}  // namespace cl

#endif  // CL_THREAD_LOCAL_HEAP_H
