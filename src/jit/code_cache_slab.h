#ifndef CL_JIT_CODE_CACHE_SLAB_H
#define CL_JIT_CODE_CACHE_SLAB_H

#include "jit/code_cache.h"

#include <cstddef>
#include <memory>
#include <span>

namespace cl::jit
{
    class CodeCacheSlab
    {
    public:
        CodeCacheSlab(std::unique_ptr<PlatformCodeSlab> platform_slab,
                      size_t page_size, size_t code_granularity, bool dedicated,
                      CodeCacheSlabIndex *slab_index);

        ~CodeCacheSlab();

        bool can_propose(size_t pessimistic_code_capacity, size_t pool_size,
                         size_t pool_alignment) const
        {
            if(dedicated_)
            {
                return false;
            }
            return reservation_fits(pessimistic_code_capacity, pool_size,
                                    pool_alignment);
        }

        MachineAddress code_address(size_t offset) const
        {
            return platform_slab_->executable_address_at(offset);
        }

        MachineAddress constant_pool_address(size_t offset) const
        {
            return platform_slab_->data_address_at(offset);
        }

        size_t code_frontier() const { return code_frontier_; }
        size_t pool_frontier() const { return pool_frontier_; }

        CodeSlice code_slice(size_t offset, size_t capacity) const
        {
            return CodeSlice(platform_slab_->executable_address_at(offset),
                             capacity);
        }

        std::span<std::byte> constant_pool(size_t offset, size_t size) const
        {
            return {static_cast<std::byte *>(
                        platform_slab_->write_pointer_at(offset)),
                    size};
        }

        Result<CodeAllocation, JitCodeError> commit(size_t code_offset,
                                                    size_t encoded_code_size,
                                                    size_t pool_offset,
                                                    size_t pool_size);

        void end_code_write() { platform_slab_->end_code_write(); }

        Result<void, JitCodeError> publish(CodeAllocation &allocation);

    private:
        bool reservation_fits(size_t reserved_code_size, size_t pool_size,
                              size_t pool_alignment) const;

        std::unique_ptr<PlatformCodeSlab> platform_slab_;
        size_t page_size_;
        size_t code_granularity_;
        bool dedicated_;
        size_t code_frontier_ = 0;
        size_t pool_frontier_;
        CodeCacheSlabIndex *slab_index_;
    };
}  // namespace cl::jit

#endif  // CL_JIT_CODE_CACHE_SLAB_H
