#ifndef CL_EXCEPTION_HANDLING_H
#define CL_EXCEPTION_HANDLING_H

#include "object_model/value.h"

#include <cstdint>

namespace cl
{
    class CodeObject;
    class VirtualMachine;

    struct ExceptionalTarget
    {
        Value *fp;
        CodeObject *code_object;
        const uint8_t *interpreted_pc;
        // Count discarded machine calls, including adapters. The catching
        // frame retains its own return, and markers never count as calls.
        uintptr_t discarded_frames;
        const void *jit_pc = nullptr;
    };

    [[nodiscard]] ExceptionalTarget
    resolve_exceptional_frame_exit(const VirtualMachine *vm, Value *fp,
                                   const uint8_t *pc, CodeObject *code_object);
}  // namespace cl

#endif  // CL_EXCEPTION_HANDLING_H
