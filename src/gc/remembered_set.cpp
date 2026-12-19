#include "gc/remembered_set.h"

#include "runtime/fatal.h"

#include <new>
#include <utility>

namespace cl::gc
{
    RememberedSet::~RememberedSet()
    {
        // Dropping outstanding records would orphan their header markers.
        assert(empty());
        while(blocks_)
        {
            auto next = std::move(blocks_->next);
            blocks_ = std::move(next);
        }
    }

    std::unique_ptr<RememberedSet::Block>
    RememberedSet::allocate_block() noexcept
    {
        std::unique_ptr<Block> block(new(std::nothrow) Block);
        if(!block)
        {
            fatal("failed to allocate remembered-set block");
        }
        return block;
    }

    void RememberedSet::advance_block_slow() noexcept
    {
        if(current_ == nullptr)
        {
            assert(!blocks_ && next_ == nullptr);
            blocks_ = allocate_block();
            current_ = blocks_.get();
        }
        else
        {
            assert(current_count() == entries_per_block);
            if(!current_->next)
            {
                current_->next = allocate_block();
            }
            current_->sealed_count = entries_per_block;
            current_ = current_->next.get();
        }
        next_ = current_->entries.data();
    }

    void RememberedSet::adopt_from(RememberedSet &&source) noexcept
    {
        assert(this != &source);
        if(source.empty())
        {
            return;
        }

        std::unique_ptr<Block> destination_spares;
        if(empty())
        {
            destination_spares = std::move(blocks_);
            blocks_ = std::move(source.blocks_);
        }
        else
        {
            current_->sealed_count = current_count();
            destination_spares = std::move(current_->next);
            current_->next = std::move(source.blocks_);
        }
        current_ = source.current_;
        next_ = source.next_;

        // Keep the incoming spare chain attached. Return our displaced cache
        // to the empty source, rather than accumulating both caches here.
        // No active receiver block or owner header is discarded/changed.
        source.blocks_ = std::move(destination_spares);
        source.current_ = source.blocks_.get();
        source.next_ =
            source.current_ ? source.current_->entries.data() : nullptr;
    }

    void RememberedSet::reset() noexcept
    {
        for_each_owner([](HeapObject *owner) {
            assert(!owner->is_forwarded());
            assert(owner->normal_generation_state() ==
                   HeapGenerationState::OldRemembered);
            owner->set_generation_state(HeapGenerationState::Old);
        });
        current_ = blocks_.get();
        next_ = current_ ? current_->entries.data() : nullptr;
    }
}  // namespace cl::gc
