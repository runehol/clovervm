#ifndef CL_TESTS_JIT_CODE_CACHE_TEST_SUPPORT_H
#define CL_TESTS_JIT_CODE_CACHE_TEST_SUPPORT_H

#include "jit/code_cache.h"
#include "runtime/machine_address_internal.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace cl::jit::test_support
{
    class FakePlatformCodeSlab final : public PlatformCodeSlab
    {
    public:
        FakePlatformCodeSlab(size_t size, uintptr_t machine_base,
                             bool *fail_commit, bool *fail_publication)
            : storage_(std::make_unique<uint8_t[]>(size)), size_(size),
              machine_base_(machine_base), fail_commit_(fail_commit),
              fail_publication_(fail_publication)
        {
        }

        ~FakePlatformCodeSlab() override { assert(!code_write_active); }

        size_t size() const override { return size_; }

        void *write_pointer_at(size_t offset) const override
        {
            assert(offset <= size_);
            return storage_.get() + offset;
        }

        MachineAddress executable_address_at(size_t offset) const override
        {
            assert(offset <= size_);
            return cl::detail::MachineAddressAccess::from_bits(machine_base_ +
                                                               offset);
        }

        MachineAddress data_address_at(size_t offset) const override
        {
            assert(offset <= size_);
            return cl::detail::MachineAddressAccess::from_bits(machine_base_ +
                                                               offset);
        }

        Result<void, JitCodeError> commit(size_t code_offset, size_t code_size,
                                          size_t pool_offset,
                                          size_t pool_size) override
        {
            committed_code_offset = code_offset;
            committed_code_size = code_size;
            committed_pool_offset = pool_offset;
            committed_pool_size = pool_size;
            if(*fail_commit_)
            {
                return Result<void, JitCodeError>::error(
                    JitCodeError::AllocationFailure);
            }
            return Result<void, JitCodeError>::ok();
        }

        void begin_code_write() override
        {
            assert(!code_write_active);
            code_write_active = true;
            ++begin_code_write_count;
        }

        void end_code_write() override
        {
            assert(code_write_active);
            code_write_active = false;
            ++end_code_write_count;
        }

        Result<void, JitCodeError> publish(size_t, size_t encoded_code_size,
                                           size_t protected_size) override
        {
            assert(!code_write_active);
            published_encoded_code_size = encoded_code_size;
            published_protected_size = protected_size;
            if(*fail_publication_)
            {
                return Result<void, JitCodeError>::error(
                    JitCodeError::PublicationFailure);
            }
            return Result<void, JitCodeError>::ok();
        }

        size_t published_encoded_code_size = 0;
        size_t published_protected_size = 0;
        size_t committed_code_offset = 0;
        size_t committed_code_size = 0;
        size_t committed_pool_offset = 0;
        size_t committed_pool_size = 0;
        size_t begin_code_write_count = 0;
        size_t end_code_write_count = 0;
        bool code_write_active = false;

    private:
        std::unique_ptr<uint8_t[]> storage_;
        size_t size_;
        uintptr_t machine_base_;
        bool *fail_commit_;
        bool *fail_publication_;
    };

    class FakePlatformCodeMemory final : public PlatformCodeMemory
    {
    public:
        FakePlatformCodeMemory(size_t page_size, size_t code_granularity)
            : page_size_(page_size), code_granularity_(code_granularity)
        {
        }

        size_t page_size() const override { return page_size_; }
        size_t code_allocation_granularity() const override
        {
            return code_granularity_;
        }

        Result<std::unique_ptr<PlatformCodeSlab>, JitCodeError>
        allocate_slab(size_t size) override
        {
            requested_sizes.push_back(size);
            if(fail_allocation)
            {
                return Result<std::unique_ptr<PlatformCodeSlab>, JitCodeError>::
                    error(JitCodeError::AllocationFailure);
            }
            auto slab = std::make_unique<FakePlatformCodeSlab>(
                size, next_machine_base, &fail_commit, &fail_publication);
            last_slab = slab.get();
            next_machine_base += size + page_size_;
            return Result<std::unique_ptr<PlatformCodeSlab>, JitCodeError>::ok(
                std::move(slab));
        }

        bool fail_allocation = false;
        bool fail_commit = false;
        bool fail_publication = false;
        std::vector<size_t> requested_sizes;
        FakePlatformCodeSlab *last_slab = nullptr;

    private:
        size_t page_size_;
        size_t code_granularity_;
        uintptr_t next_machine_base = 0x10000000;
    };

    struct CacheAndPlatform
    {
        explicit CacheAndPlatform(size_t code_granularity,
                                  size_t standard_slab_size = 64 * 1024)
        {
            auto owned_platform = std::make_unique<FakePlatformCodeMemory>(
                PageSize, code_granularity);
            platform = owned_platform.get();
            cache = std::make_unique<CodeCache>(std::move(owned_platform),
                                                standard_slab_size);
        }

        static constexpr size_t PageSize = 4096;
        FakePlatformCodeMemory *platform;
        std::unique_ptr<CodeCache> cache;
    };

}  // namespace cl::jit::test_support

#endif  // CL_TESTS_JIT_CODE_CACHE_TEST_SUPPORT_H
