#ifndef CL_NATIVE_STACK_H
#define CL_NATIVE_STACK_H

#include "runtime/interpreter.h"
#include "util/compiler.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cl
{
    extern "C"
    {
        extern const char cl_interpreter_marker;
        extern const char cl_interpreter_resume;
#if defined(__aarch64__)
        const char *cl_strip_return_pc(const char *pc);
#endif
    }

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

        static bool is_interpreter_pc(const char *site)
        {
            return site == &cl_interpreter_marker ||
                   site == &cl_interpreter_resume;
        }

        template <typename Visitor>
        void visit_interpreted_frames(Visitor &&visitor) const
        {
            visit_frames([&](Value *current, const char *site,
                             const Value *lower, Value *previous) {
                if(is_interpreter_pc(site))
                    visitor(current, lower, previous);
            });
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
