#ifndef CL_JIT_CODE_CACHE_TYPES_H
#define CL_JIT_CODE_CACHE_TYPES_H

#include "runtime/machine_address.h"
#include "runtime/machine_address_range_index.h"
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cl::jit
{
    class CodeCacheSlab;
    using CodeCacheSlabIndex = MachineAddressRangeIndex<CodeCacheSlab>;

    enum class JitCodeError : uint8_t
    {
        PoolOutOfRange,
        StackOffsetOutOfRange,
        ReferenceMapTooLarge,
        UnsupportedInstruction,
        AllocationFailure,
        PublicationFailure,
    };

    class CodeSlice
    {
    public:
        CodeSlice(MachineAddress execute_address, size_t capacity)
            : execute_address_(execute_address), capacity_(capacity)
        {
            assert(execute_address.offset_within(4) == 0);
        }

        static constexpr size_t execute_address_offset()
        {
            return offsetof(CodeSlice, execute_address_);
        }
        MachineAddress execute_address() const { return execute_address_; }
        size_t capacity() const { return capacity_; }

    private:
        MachineAddress execute_address_;
        size_t capacity_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_CODE_CACHE_TYPES_H
