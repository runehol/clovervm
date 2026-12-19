#ifndef CL_GC_REMEMBERED_SET_H
#define CL_GC_REMEMBERED_SET_H

#include "object_model/heap_object.h"
#include "util/compiler.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <functional>
#include <memory>

namespace cl::gc
{
    // Single-writer, borrowed old owners. Header generation state deduplicates
    // records across all sets participating in the same collection. Owners
    // must remain alive and non-forwarded through reset().
    // Recording an owner does not root it or trigger a safepoint.
    class RememberedSet
    {
    public:
        RememberedSet() noexcept = default;
        ~RememberedSet();

        RememberedSet(const RememberedSet &) = delete;
        RememberedSet &operator=(const RememberedSet &) = delete;
        RememberedSet(RememberedSet &&) = delete;
        RememberedSet &operator=(RememberedSet &&) = delete;

        // After a store: child is its decoded pointer, or null for an inline
        // value. No forwarded objects or concurrent header transitions.
        void record_store(HeapObject *owner, HeapObject *child) noexcept
        {
            assert(owner != nullptr && !owner->is_forwarded());
            if(owner->normal_generation_state() != HeapGenerationState::Old ||
               child == nullptr)
            {
                return;
            }
            assert(!child->is_forwarded());
            if(child->normal_generation_state() != HeapGenerationState::Young)
            {
                return;
            }
            record_unremembered_owner(owner);
        }

        // Caller has established exactly Old (not Young or OldRemembered),
        // and a non-forwarded owner. Child/tag checks and rejection ordering
        // belong to the caller; conservatively recording an owner is allowed.
        void record_unremembered_owner(HeapObject *owner) noexcept
        {
            assert(owner != nullptr && !owner->is_forwarded());
            assert(owner->normal_generation_state() ==
                   HeapGenerationState::Old);
            remember(owner);
        }

        // Publish a fully constructed stable or immortal owner directly from
        // its provisional generation, before it becomes visible to a collector.
        void record_new_owner(HeapObject *owner) noexcept
        {
            assert(owner != nullptr && !owner->is_forwarded());
            assert(owner->is_non_moving());
            assert(owner->normal_generation_state() ==
                   HeapGenerationState::Young);
            remember(owner);
        }

        bool empty() const noexcept { return used_ == 0; }

        // Do not record/reset during enumeration. The visitor may perform
        // collector-only allocation, but must preserve owner storage.
        template <typename Visitor> void for_each_owner(Visitor &&visitor) const
        {
            for(const Block *block = blocks_.get(); block != nullptr;
                block = block->next.get())
            {
                size_t count = block == current_ ? used_ : block->sealed_count;
                for(size_t index = 0; index < count; ++index)
                {
                    std::invoke(visitor, block->entries[index]);
                }
                if(block == current_)
                {
                    break;
                }
            }
        }

        // Requires valid, unforwarded owners. Reset before full root discovery
        // or teardown, or after minor strong closure and weak repair.
        // Retain blocks for reuse and ignore inactive cells.
        void reset() noexcept;

        // Serialized handoff between distinct sets in the same collection.
        // Splice active source blocks without changing owner flags or entry
        // addresses. Receive the entire source chain, retaining our active
        // prefix; source receives our former spare chain and becomes empty.
        // An empty source is a no-op. Constant pointer/count
        // work only: no allocation, deallocation, or owner/entry traversal.
        // Both sets' owners must remain valid/non-forwarded.
        void adopt_from(RememberedSet &&source) noexcept;

    private:
        static constexpr size_t entries_per_block = 510;
        struct Block
        {
            std::unique_ptr<Block> next;
            // Meaningful only before current_. Written when sealing a block
            // at rollover or handoff; current_ always uses the hot used_.
            size_t sealed_count;
            // Intentionally uninitialized until appended; only active cells
            // are read. Link, count and pointers occupy 4 KiB on our targets.
            std::array<HeapObject *, entries_per_block> entries;
        };
        static_assert(sizeof(Block) == 4096);

        static std::unique_ptr<Block> allocate_block() noexcept;
        void advance_block_slow() noexcept;

        void remember(HeapObject *owner) noexcept
        {
            if(unlikely(current_ == nullptr || used_ == entries_per_block))
            {
                advance_block_slow();
            }
            current_->entries[used_++] = owner;
            owner->set_generation_state(HeapGenerationState::OldRemembered);
        }

        // Blocks preceding current_ are sealed (possibly partial). Blocks
        // following it are spare; their counts and entries are ignored.
        std::unique_ptr<Block> blocks_;
        Block *current_ = nullptr;
        size_t used_ = 0;
    };
}  // namespace cl::gc

#endif  // CL_GC_REMEMBERED_SET_H
