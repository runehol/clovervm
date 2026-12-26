#include "jit/aarch64_stubs.h"
#include "jit/aarch64_assembler.h"

namespace cl::jit
{
    namespace
    {
        CodeCache make_stub_cache()
        {
            auto memory = make_preferred_code_memory();
            const size_t page_size = memory->page_size();
            return CodeCache(std::move(memory), page_size);
        }
    }  // namespace
    AArch64Stubs::AArch64Stubs() : cache_(make_stub_cache()) {}

    Result<MachineAddress, JitCodeError>
    AArch64Stubs::publish(AArch64MacroAssembler &assembler)
    {
        // Stub code has no JitCodeObject to trace a managed constant pool.
        assert(assembler.emitter().tagged_value_count() == 0);
        CodeAllocation allocation =
            CL_TRY(assembler.emitter().finalize(cache_));
        CL_TRY(cache_.publish(allocation));
        return Result<MachineAddress, JitCodeError>::ok(
            allocation.code.execute_address());
    }

    Result<void, JitCodeError> AArch64Stubs::initialize(ThreadState &)
    {
        return Result<void, JitCodeError>::ok();
    }
}  // namespace cl::jit
