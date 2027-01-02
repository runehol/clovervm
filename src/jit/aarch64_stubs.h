#ifndef CL_JIT_AARCH64_STUBS_H
#define CL_JIT_AARCH64_STUBS_H

#include "jit/code_cache.h"
#include <optional>

namespace cl
{
    class ThreadState;
    class VirtualMachine;
}  // namespace cl

namespace cl::jit
{
    class AArch64MacroAssembler;

    struct AArch64StubEntries
    {
        MachineAddress box_f64;
        MachineAddress poll;
        MachineAddress remember;
    };

    // A VM owns one immutable set of entries. The private cache keeps their
    // executable addresses valid independently of the compiling thread.
    class AArch64Stubs
    {
        friend class cl::VirtualMachine;

    public:
        AArch64Stubs();
        AArch64StubEntries entries() const { return entries_.value(); }

    private:
        [[nodiscard]] Result<void, JitCodeError>
        initialize(ThreadState &thread);
        [[nodiscard]] Result<MachineAddress, JitCodeError>
        publish(AArch64MacroAssembler &assembler);
        CodeCache cache_;
        std::optional<AArch64StubEntries> entries_;
    };
}  // namespace cl::jit
#endif
