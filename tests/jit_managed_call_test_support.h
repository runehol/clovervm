#ifndef CL_TESTS_JIT_MANAGED_CALL_TEST_SUPPORT_H
#define CL_TESTS_JIT_MANAGED_CALL_TEST_SUPPORT_H

#include "jit/graph_builder.h"
#include "jit/jit_code_object.h"
#include "memory/root.h"
#include "runtime/machine_address_internal.h"
#include "runtime/thread_state.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cl::jit::test_support
{
    // The IR borrows the target. These fixtures never execute the code.
    inline StackHeapRoot<JitCodeObject>
    make_compiled_target(ThreadState &thread)
    {
        alignas(16) static constexpr uint32_t placeholder = 0;
        const MachineAddress address =
            cl::detail::MachineAddressAccess::from_pointer(&placeholder);
        return StackHeapRoot<JitCodeObject>(
            &thread, thread.make_internal_raw<JitCodeObject>(
                         CodeSlice(address, sizeof(placeholder)), address,
                         std::span<std::byte>{}, 0, sizeof(placeholder),
                         FrameLayout(0, 0, 0), ReferenceMapTable{}));
    }

    inline Block *build_mapped_call_block(GraphBuilder &builder,
                                          InstructionKind kind,
                                          JitCodeObject *target,
                                          ReferenceMapId id)
    {
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::span<const TaggedValueRef> args;
        if(kind == InstructionKind::ManagedCallWithRefMap)
            builder.emplace_instruction<ManagedCallWithRefMapInstruction>(
                entry, args, target, BytecodePCOffset{7}, id);
        else
        {
            assert(kind == InstructionKind::ManagedClosureCallWithRefMap);
            builder
                .emplace_instruction<ManagedClosureCallWithRefMapInstruction>(
                    entry, TaggedValueRef(value), args, target,
                    BytecodePCOffset{7}, id);
        }
        builder.emplace_instruction<BareReturnInstruction>(
            entry, TaggedValueRef(value));
        return entry;
    }
}  // namespace cl::jit::test_support

#endif  // CL_TESTS_JIT_MANAGED_CALL_TEST_SUPPORT_H
