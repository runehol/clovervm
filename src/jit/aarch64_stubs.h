#ifndef CL_JIT_AARCH64_STUBS_H
#define CL_JIT_AARCH64_STUBS_H

#include "jit/code_cache.h"

namespace cl
{
    class ThreadState;
    class VirtualMachine;
}  // namespace cl

namespace cl::jit
{
    class AArch64MacroAssembler;

    // A VM owns one immutable set of entries. The private cache keeps their
    // executable addresses valid independently of the compiling thread.
    class AArch64Stubs
    {
        friend class cl::VirtualMachine;

    public:
        AArch64Stubs();

    private:
        [[nodiscard]] Result<void, JitCodeError>
        initialize(ThreadState &thread);
        [[nodiscard]] Result<MachineAddress, JitCodeError>
        publish(AArch64MacroAssembler &assembler);
        CodeCache cache_;
    };
}  // namespace cl::jit
#endif
