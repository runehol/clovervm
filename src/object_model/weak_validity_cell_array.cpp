#include "object_model/weak_validity_cell_array.h"

#include "gc/write_barrier.h"
#include "object_model/vm_array.h"
#include "runtime/virtual_machine.h"

#include <algorithm>
#include <cassert>
#include <cstddef>

namespace cl
{
    WeakValidityCellArray::WeakValidityCellArray(ThreadState *thread)
        : backing(thread->get_machine()->empty_validity_cell_array_backing())
    {
    }

    void WeakValidityCellArray::grow(ThreadState *thread, HeapObject *owner)
    {
        const size_t count = size();
        assert(count == capacity());
        const size_t next_capacity = detail::grown_capacity(count, count + 1);
        auto *next = thread->make_internal_raw<Backing>(next_capacity);
        // Fresh backings are young. Publish only after initialization.
        std::copy_n(backing->elements, count, next->elements);
        std::fill(next->elements + count, next->elements + next_capacity,
                  nullptr);
        next->set_size(count);
        barrier_store<BarrierStrategy::OwnerFirst>(
            thread, owner, this, &WeakValidityCellArray::backing, next);
    }

    void WeakValidityCellArray::attach(ThreadState *thread, HeapObject *owner,
                                       ValidityCell *cell)
    {
        assert(cell && cell->is_valid());
        // Long-lived dependencies can fill the front. Repeated mutation
        // tends to leave a reusable entry near the end.
        constexpr size_t max_reuse_scan = 8;
        const size_t count = size();
        size_t index = count;
        for(size_t offset = 0; offset < std::min(count, max_reuse_scan);
            ++offset)
        {
            const size_t candidate = count - 1 - offset;
            if(!backing->elements[candidate]->is_valid())
            {
                index = candidate;
                break;
            }
        }
        if(index == capacity())
            grow(thread, owner);
        auto *storage = backing.extract();
        ensure_write_barrier<BarrierStrategy::OwnerFirst>(thread, storage,
                                                          cell);
        storage->elements[index] = cell;
        if(index == count)
            storage->set_size(count + 1);
    }

    void WeakValidityCellArray::invalidate_all()
    {
        const size_t count = size();
        if(!count)
            return;  // Never write to the shared empty backing.
        for(size_t i = 0; i < count; ++i)
        {
            backing->elements[i]->invalidate();
            backing->elements[i] = nullptr;
        }
        backing->set_size(0);
    }

    // The entire prefix is one unit. Compaction cannot invalidate
    // another deferred unit, even when only the backing is remembered.
    gc::WeakRepairResult
    WeakValidityCellArrayBacking::repair(WeakValidityCellArrayBacking &array,
                                         WeakResolver resolve)
    {
        const size_t count = array.size();
        bool pending = false;
        // The read-only verifier returns Pending for every target.
        // It must see every edge, including those after the first miss.
        for(size_t i = 0; i < count; ++i)
            pending |=
                resolve(array.elements[i]).state == gc::WeakState::Pending;
        if(pending)
            return gc::WeakRepairResult::Pending;

        size_t kept = 0;
        for(size_t i = 0; i < count; ++i)
        {
            auto result = resolve(array.elements[i]);
            assert(result.state != gc::WeakState::Pending);
            if(result.state == gc::WeakState::Dead)
                continue;
            auto *cell = static_cast<ValidityCell *>(result.target);
            if(cell->is_valid())
                array.elements[kept++] = cell;
        }
        std::fill(array.elements + kept, array.elements + count, nullptr);
        array.set_size(kept);
        return gc::WeakRepairResult::Complete;
    }

}  // namespace cl
