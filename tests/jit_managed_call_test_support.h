#ifndef CL_TESTS_JIT_MANAGED_CALL_TEST_SUPPORT_H
#define CL_TESTS_JIT_MANAGED_CALL_TEST_SUPPORT_H

#include "jit/code_cache.h"
#include "jit/graph_builder.h"
#include "jit/jit_code_object.h"
#include "memory/root.h"
#include "runtime/fatal.h"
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
        CodeCache &cache = thread.code_cache();
        auto proposal = cache.propose(sizeof(uint32_t), 0, 1);
        if(!proposal)
            fatal("cannot allocate managed call test target");
        auto allocation = proposal.value().commit(sizeof(uint32_t));
        if(!allocation)
            fatal("cannot commit managed call test target");
        CodeAllocation &target = allocation.value();
        *reinterpret_cast<uint32_t *>(target.writable_code().data()) = 0;
        if(!cache.publish(target))
            fatal("cannot publish managed call test target");

        return StackHeapRoot<JitCodeObject>(
            &thread, thread.make_internal_raw<JitCodeObject>(
                         thread.get_machine(), nullptr, target.code,
                         target.code.execute_address(), target.constant_pool(),
                         0, target.encoded_code_size(), FrameLayout(0, 0, 0),
                         ReferenceMapTable{}));
    }

    inline Block *build_mapped_call_block(GraphBuilder &builder,
                                          InstructionKind kind,
                                          JitCodeObject *target,
                                          ReferenceMapId id)
    {
        Block *entry = builder.emplace_block();
        auto value = builder.emplace_parameter<ParameterInstruction>(entry);
        std::span<const TaggedValueRef> args;
        if(kind == InstructionKind::DirectManagedCallWithRefMap)
            builder.emplace_instruction<DirectManagedCallWithRefMapInstruction>(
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
