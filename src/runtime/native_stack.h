#ifndef CL_NATIVE_STACK_H
#define CL_NATIVE_STACK_H

#include "runtime/interpreter.h"
#include "util/compiler.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cl
{
    class VirtualMachine;

    extern "C"
    {
        extern const char cl_interpreter_marker;
        extern const char cl_interpreter_resume;
#if defined(__aarch64__)
        extern const char cl_resume_interpreter_from_jit;
        extern const char cl_resume_jit_from_interpreter;
        extern const char cl_resume_jit_from_intrinsic;
        extern const char cl_resume_jit_from_side_exit;
        const char *cl_strip_return_pc(const char *pc);
#endif
    }

    enum class StaticFrameKind : uint8_t
    {
        Interpreter,
        InterpreterToJit,
        JitToInterpreter,
        NativeOrJit
    };

    enum class FrameKind : uint8_t
    {
        Interpreter = static_cast<uint8_t>(StaticFrameKind::Interpreter),
        InterpreterToJit =
            static_cast<uint8_t>(StaticFrameKind::InterpreterToJit),
        JitToInterpreter =
            static_cast<uint8_t>(StaticFrameKind::JitToInterpreter),
        Native,
        Jit
    };

    inline StaticFrameKind classify_frame(const char *pc)
    {
        if(pc == &cl_interpreter_marker || pc == &cl_interpreter_resume)
            return StaticFrameKind::Interpreter;
#if defined(__aarch64__)
        if(pc == &cl_resume_interpreter_from_jit)
            return StaticFrameKind::InterpreterToJit;
        if(pc == &cl_resume_jit_from_interpreter ||
           pc == &cl_resume_jit_from_side_exit)
            return StaticFrameKind::JitToInterpreter;
#endif
        return StaticFrameKind::NativeOrJit;
    }

    FrameKind classify_frame(const VirtualMachine *vm, const char *pc);

    // Both ports save the caller's frame pointer followed by its return PC.
    // Read the machine words by copy, including records owned by the compiler.
    struct NativeFrameRecord
    {
        Value *previous;
        const char *return_pc;
    };
    static_assert(sizeof(NativeFrameRecord) == 2 * sizeof(Value));

    // A synchronous walk of a suspended, frame-pointer-preserving stack.
    // The capture frame supplies the lower bound. The outermost return
    // address marks the end of the chain.
    struct NativeStackWalk
    {
        Value *fp;
        const char *pc;
        uintptr_t low;

        // Start at the live caller, never at this helper's expired frame.
        // Consume the result before returning from the safepoint.
        static NOINLINE NativeStackWalk from_native_safepoint()
        {
            void *frame = __builtin_frame_address(0);
            Value *caller;
            std::memcpy(&caller, frame, sizeof(caller));
            return {
                caller, static_cast<const char *>(__builtin_return_address(0)),
                reinterpret_cast<uintptr_t>(frame) + sizeof(NativeFrameRecord)};
        }

        template <typename Visitor> void visit_frames(Visitor &&visitor) const
        {
            Value *current = fp;
            const char *site = pc;
            uintptr_t lower = low;
            for(;;)
            {
                uintptr_t address = reinterpret_cast<uintptr_t>(current);
                // A truncated walk would silently lose live roots.
                if(address < lower || address % alignof(NativeFrameRecord) != 0)
                    std::abort();

                NativeFrameRecord record;
                std::memcpy(&record, current, sizeof(record));
                uintptr_t previous =
                    reinterpret_cast<uintptr_t>(record.previous);
                if(previous < address + sizeof(record))
                    std::abort();

                visitor(current, site, reinterpret_cast<const Value *>(lower),
                        record.previous);

                // The saved PC identifies the caller. Recursive entry is
                // ordinary native code. Only the outermost entry ends the walk.
                site = record.return_pc;
#if defined(__aarch64__)
                site = cl_strip_return_pc(site);
#endif
                if(site == &cl_outermost_return)
                    return;
                lower = address + sizeof(record);
                current = record.previous;
            }
        }
    };
}  // namespace cl

#endif  // CL_NATIVE_STACK_H
