#include "interpreter_offsets.h"
#if defined(__APPLE__)
#define CL_ASM_SYMBOL(name) _##name
#define CL_ASM_HIDDEN(name) .private_extern CL_ASM_SYMBOL(name)
#else
#define CL_ASM_SYMBOL(name) name
#define CL_ASM_HIDDEN(name) .hidden CL_ASM_SYMBOL(name)
#endif

/*
 * Clover's interpreter functions use Clang's preserve_none convention. Their
 * six-argument signature has a fixed AArch64 register assignment:
 *
 *     x20  tagged accumulator
 *     x21  frame pointer
 *     x22  interpreter PC
 *     x23  dispatch pointer
 *     x24  current CodeObject *
 *     x25  active ThreadState *
 *
 * preserve_none does not require the callee to preserve ordinary register
 * state. These handwritten thunks therefore retain or rebuild the fixed
 * interpreter registers explicitly. The transition executor is an ordinary
 * C++ AAPCS call, under which x20-x25 remain callee-saved.
 */

.text
.p2align 2

// The interpreter calls the vector entry with the function in x20 and
// its CodeObject in x24. Keep the original vector above our frame record.
// Only the register prefix and the outgoing overflow copy are live in JIT code.
.macro vector_entry name, count
    .globl \name
#if defined(__APPLE__)
    .private_extern \name
#else
    .hidden \name
#endif
\name:
    ldr x16, [x24, #CL_CODE_JIT_CALL_ENTRY]
    .if \count >= 2
    ldp x0, x1, [sp]
    .endif
    .if \count >= 4
    ldp x2, x3, [sp, #16]
    .endif
    .if \count >= 6
    ldp x4, x5, [sp, #32]
    .endif
    .if \count >= 8
    ldp x6, x7, [sp, #48]
    .endif
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    .if \count == 8
    // Push padded argument pairs from the end, leaving argument 8 at SP.
    ldr w9, [x24, #CL_CODE_ARGUMENT_BYTES]
    subs w9, w9, #64
    b.ls Lcall_jit
    add x10, x29, #80  // frame record + eight register arguments
    add x10, x10, x9
1:
    ldp x11, x12, [x10, #-16]!
    stp x11, x12, [sp, #-16]!
    subs w9, w9, #16
    b.ne 1b
    .else
    b Lcall_jit
    .endif
.endm

vector_entry CL_ASM_SYMBOL(cl_aarch64_interpreter_tail_enter_jit_0), 0
vector_entry CL_ASM_SYMBOL(cl_aarch64_interpreter_tail_enter_jit_2), 2
vector_entry CL_ASM_SYMBOL(cl_aarch64_interpreter_tail_enter_jit_4), 4
vector_entry CL_ASM_SYMBOL(cl_aarch64_interpreter_tail_enter_jit_6), 6
vector_entry CL_ASM_SYMBOL(cl_aarch64_interpreter_tail_enter_jit_8), 8

Lcall_jit:
    blr x16
.globl CL_ASM_SYMBOL(cl_resume_interpreter_from_jit)
CL_ASM_HIDDEN(cl_resume_interpreter_from_jit)
CL_ASM_SYMBOL(cl_resume_interpreter_from_jit):
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

// x20 is the function. Build the complete interpreter argument vector
// below our frame record, leaving the caller's outgoing area intact.
.macro interpreter_entry name, count
    .globl \name
#if defined(__APPLE__)
    .private_extern \name
#else
    .hidden \name
#endif
\name:
    ldr x24, [x20, #CL_FUNCTION_CODE_OBJECT]
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    .if \count == 8
    // Incoming overflow starts immediately above the frame record.
    ldr w9, [x24, #CL_CODE_ARGUMENT_BYTES]
    subs w9, w9, #64
    b.ls 2f
    add x10, x29, #16
    add x10, x10, x9
1:
    ldp x11, x12, [x10, #-16]!
    stp x11, x12, [sp, #-16]!
    subs w9, w9, #16
    b.ne 1b
2:
    .endif
    .if \count
    sub sp, sp, #(\count * 8)
    stp x0, x1, [sp]
    .endif
    .if \count >= 4
    stp x2, x3, [sp, #16]
    .endif
    .if \count >= 6
    stp x4, x5, [sp, #32]
    .endif
    .if \count >= 8
    stp x6, x7, [sp, #48]
    .endif
    .if \count < 8
    b Lcall_interpreter
    .endif
.endm

interpreter_entry CL_ASM_SYMBOL(cl_aarch64_jit_tail_enter_interpreter_0), 0
interpreter_entry CL_ASM_SYMBOL(cl_aarch64_jit_tail_enter_interpreter_2), 2
interpreter_entry CL_ASM_SYMBOL(cl_aarch64_jit_tail_enter_interpreter_4), 4
interpreter_entry CL_ASM_SYMBOL(cl_aarch64_jit_tail_enter_interpreter_6), 6
interpreter_entry CL_ASM_SYMBOL(cl_aarch64_jit_tail_enter_interpreter_8), 8

Lcall_interpreter:
    bl CL_ASM_SYMBOL(cl_interpreter_enter)
.globl CL_ASM_SYMBOL(cl_resume_jit_from_interpreter)
CL_ASM_HIDDEN(cl_resume_jit_from_interpreter)
CL_ASM_SYMBOL(cl_resume_jit_from_interpreter):
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

// x16 points to BeginTransition. Preserve all allocated registers before
// computing the interpreter frame and stack pointers.
.globl CL_ASM_SYMBOL(cl_aarch64_jit_side_exit)
CL_ASM_HIDDEN(cl_aarch64_jit_side_exit)
CL_ASM_SYMBOL(cl_aarch64_jit_side_exit):
    // TransitionExecutionContext is the first ThreadState member, and its
    // register file is at offset zero. Save every allocator-visible GPR while
    // the compiled values are still live.
    stp x0, x1, [x25, #0]
    stp x2, x3, [x25, #16]
    stp x4, x5, [x25, #32]
    stp x6, x7, [x25, #48]
    stp x8, x9, [x25, #64]
    stp x10, x11, [x25, #80]
    stp x12, x13, [x25, #96]
    stp x14, x15, [x25, #112]
    stp x19, x20, [x25, #152]
    stp x21, x22, [x25, #168]
    stp x23, x24, [x25, #184]
    stp x26, x27, [x25, #208]
    str x28, [x25, #224]

    // Save the low 64 bits of every allocator-visible SIMD register into the
    // architectural-number-indexed second half of the register file.
    stp d0, d1, [x25, #256]
    stp d2, d3, [x25, #272]
    stp d4, d5, [x25, #288]
    stp d6, d7, [x25, #304]
    stp d16, d17, [x25, #384]
    stp d18, d19, [x25, #400]
    stp d20, d21, [x25, #416]
    stp d22, d23, [x25, #432]
    stp d24, d25, [x25, #448]
    stp d26, d27, [x25, #464]
    stp d28, d29, [x25, #480]

    // BeginTransition words 1 and 2 count slots below the compiled FP.
    // Reserve both layouts while the executor reads the compiled spills.
    ldp w9, w10, [x16, #4]
    sub x21, x29, x9, lsl #3
    sub sp, x29, x10, lsl #3

    mov x0, x25  // ThreadState *
    mov x1, x16  // const TransitionInstruction * selected by the side exit
    mov x2, x21  // Value * for the destination interpreter frame
    bl CL_ASM_SYMBOL(cl_execute_transition_program)

    // Pair the interpreter's eventual ret with a real call so the return
    // predictor and guarded control stack see the same link as the frame.
    bl Lresume_recovered_interpreter
.globl CL_ASM_SYMBOL(cl_resume_jit_from_side_exit)
CL_ASM_HIDDEN(cl_resume_jit_from_side_exit)
CL_ASM_SYMBOL(cl_resume_jit_from_side_exit):
    b CL_ASM_SYMBOL(cl_resume_jit_from_interpreter)

Lresume_recovered_interpreter:
    // The executor has consumed any spills overlapping the new record.
    stp x29, x30, [x21]
    mov x29, x21
    b CL_ASM_SYMBOL(cl_interpreter_resume)

#if !defined(__APPLE__)
.section .note.GNU-stack,"",%progbits
#endif
