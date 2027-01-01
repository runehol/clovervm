#include "interpreter_offsets.h"

#if defined(__APPLE__)
#define SYM(name) _##name
#define HIDDEN(name) .private_extern name
#else
#define SYM(name) name
#define HIDDEN(name) .hidden name
#endif

.text
.p2align 2
.macro reserve entry, binder
    .globl \entry
    HIDDEN(\entry)
\entry:
    ldr w10, [x23, #CL_FUNCTION_ARGUMENT_BYTES]
    sub sp, sp, x10
    b \binder
.endm

.macro reserve_implicit entry, binder
    .globl \entry
    HIDDEN(\entry)
\entry:
    ldr w10, [x23, #CL_FUNCTION_ARGUMENT_BYTES]
    sub sp, sp, x10
    mov x22, sp
    b \binder
.endm

#define CL_RESERVATION(entry, binder) reserve SYM(entry), SYM(binder)
#define CL_IMPLICIT_RESERVATION(entry, binder) reserve_implicit SYM(entry), SYM(binder)
#include "runtime/call_reservation.def"
#undef CL_IMPLICIT_RESERVATION
#undef CL_RESERVATION

// Narrow CallPositional only. Copy descending temporaries into ascending
// parameters, then save the caller's continuation. No receiver or padding copy.
.macro fixed_positional entry, arity
    .globl \entry
    HIDDEN(\entry)
\entry:
    .if \arity
    ldrsb x9, [x22, #2]
    .if \arity == 1
    ldr x10, [x21, x9, lsl #3]
    str x10, [sp, #-16]!
    .else
    add x9, x21, x9, lsl #3
    ldp x11, x10, [x9, #-8]
    .if \arity == 2
    stp x10, x11, [sp, #-16]!
    .elseif \arity == 3
    ldur x12, [x9, #-16]
    stp x10, x11, [sp, #-32]!
    str x12, [sp, #16]
    .else
    ldp x13, x12, [x9, #-24]
    stp x10, x11, [sp, #-32]!
    stp x12, x13, [sp, #16]
    .endif
    .endif
    .endif
    add x22, x22, #5
    stur x22, [x21, #-8]
    mov x20, x23
    mov x21, sp
    b SYM(cl_interpreter_call)
.endm

fixed_positional SYM(reserve_fixed_0), 0
fixed_positional SYM(reserve_fixed_1), 1
fixed_positional SYM(reserve_fixed_2), 2
fixed_positional SYM(reserve_fixed_3), 3
fixed_positional SYM(reserve_fixed_4), 4

// C++ selects the entry. The saved return PC distinguishes the outer
// boundary from a callback. Adapter parameter zero holds the callable.
// The byte size includes that slot and padding, the copy count excludes both.
.macro native_entry entry, continuation
    .globl \entry
    HIDDEN(\entry)
    .globl \continuation
    HIDDEN(\continuation)
\entry:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr w9, [x24, #CL_CODE_ARGUMENT_BYTES]
    sub sp, sp, x9
    str x20, [sp]
    cbz x22, 2f
    add x9, sp, #8
1:
    ldr x10, [x21], #8
    str x10, [x9], #8
    subs x22, x22, #1
    b.ne 1b
2:
    mov x20, xzr
    bl SYM(cl_interpreter_enter)
\continuation:
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
.endm

native_entry SYM(cl_outermost_entry), SYM(cl_outermost_return)
native_entry SYM(cl_recursive_entry), SYM(cl_recursive_return)

.macro restore_interpreter_stack
    ldr w10, [x24, #CL_CODE_BELOW_FP_SLOTS]
    sub x11, x29, x10, lsl #3
    mov sp, x11
    adr x30, SYM(cl_interpreter_marker)
.endm

// The second musttail supplies the tagged function and bound vector.
// The instruction after the machine call identifies an interpreted caller.
.globl SYM(cl_interpreter_call)
HIDDEN(SYM(cl_interpreter_call))
SYM(cl_interpreter_call):
    ldr x24, [x20, #CL_FUNCTION_CODE_OBJECT]
    ldr x16, [x24, #CL_CODE_CALL_ENTRY]
    blr x16
.globl SYM(cl_interpreter_resume)
HIDDEN(SYM(cl_interpreter_resume))
SYM(cl_interpreter_resume):
    mov x20, x0
    mov x21, x29
    ldur x24, [x29, #-16]
    restore_interpreter_stack
    b SYM(op_resume_interpreter)

// The handler PC is explicit. Preserve the catching frame's incoming link.
.globl SYM(cl_interpreter_catch)
HIDDEN(SYM(cl_interpreter_catch))
SYM(cl_interpreter_catch):
    mov x29, x21
    restore_interpreter_stack
    b SYM(op_dispatch_catch)

// Adopt the vector above the machine record. The C++ Enter handler
// initializes the ordinary slots and continuation pair before polling.
.globl SYM(cl_interpreter_enter)
HIDDEN(SYM(cl_interpreter_enter))
SYM(cl_interpreter_enter):
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr w10, [x24, #CL_CODE_BELOW_FP_SLOTS]
    sub x11, x29, x10, lsl #3
    mov sp, x11
    mov x10, #2                  // Value::not_present()
    stp x24, x10, [x29, #-16]
    mov x21, x29
    adr x30, SYM(cl_interpreter_marker)
    b SYM(op_enter_interpreter)

// Leave the arguments in place. The caller restores its own stack extent.
.globl SYM(cl_interpreter_return)
HIDDEN(SYM(cl_interpreter_return))
SYM(cl_interpreter_return):
    mov x0, x20
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

.globl SYM(cl_interpreter_marker)
HIDDEN(SYM(cl_interpreter_marker))
SYM(cl_interpreter_marker):
    brk #0

// The caller's bound vector starts at fp[2]. Load only actual arguments,
// leaving alignment padding untouched. x0 carries the thread.
.macro intrinsic_adapter entry, resume, arity
    .globl \entry
    HIDDEN(\entry)
\entry:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr x16, [x24, #CL_CODE_NATIVE_FUNCTION_TARGETS]
    mov x0, x25
    .if \arity >= 2
    ldp x1, x2, [x29, #16]
    .elseif \arity == 1
    ldr x1, [x29, #16]
    .endif
    .if \arity >= 4
    ldp x3, x4, [x29, #32]
    .elseif \arity == 3
    ldr x3, [x29, #32]
    .endif
    .if \arity >= 6
    ldp x5, x6, [x29, #48]
    .elseif \arity == 5
    ldr x5, [x29, #48]
    .endif
    .if \arity == 7
    ldr x7, [x29, #64]
    .endif
    blr x16
    .globl \resume
    HIDDEN(\resume)
\resume:
    cmp x0, #3                  // Value::exception_marker()
    b.eq Lnative_exception
    ldp x29, x30, [sp], #16
    ret
.endm

.globl SYM(cl_native_adapters_begin)
HIDDEN(SYM(cl_native_adapters_begin))
SYM(cl_native_adapters_begin):
#define CL_NATIVE_ADAPTER_ARITY(n) intrinsic_adapter SYM(cl_interpreter_to_intrinsic##n), SYM(cl_resume_interpreter_from_intrinsic##n), n
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY

// Enter at the highest required move and fall through. The JIT passes
// arguments in x0..x6. Shift them up before installing the thread in x0.
.macro jit_intrinsic_entry entry
    .globl \entry
    HIDDEN(\entry)
\entry:
.endm

jit_intrinsic_entry SYM(cl_jit_to_intrinsic7)
    mov x7, x6
jit_intrinsic_entry SYM(cl_jit_to_intrinsic6)
    mov x6, x5
jit_intrinsic_entry SYM(cl_jit_to_intrinsic5)
    mov x5, x4
jit_intrinsic_entry SYM(cl_jit_to_intrinsic4)
    mov x4, x3
jit_intrinsic_entry SYM(cl_jit_to_intrinsic3)
    mov x3, x2
jit_intrinsic_entry SYM(cl_jit_to_intrinsic2)
    mov x2, x1
jit_intrinsic_entry SYM(cl_jit_to_intrinsic1)
    mov x1, x0
jit_intrinsic_entry SYM(cl_jit_to_intrinsic0)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr x16, [x20, #CL_FUNCTION_CODE_OBJECT]
    ldr x16, [x16, #CL_CODE_NATIVE_FUNCTION_TARGETS]
    mov x0, x25
    blr x16
.globl SYM(cl_resume_jit_from_intrinsic)
HIDDEN(SYM(cl_resume_jit_from_intrinsic))
SYM(cl_resume_jit_from_intrinsic):
    cmp x0, #3
    b.eq Lnative_exception
    ldp x29, x30, [sp], #16
    ret

// fp[-4..-1] is clover_context. fp[-12..-5] are seven handle
// cells and the link to the first overflow chunk.
.macro init_extension_context
    mov x9, #2                  // Value::not_present()
    stp x9, x9, [x29, #-96]
    stp x9, x9, [x29, #-80]
    stp x9, x9, [x29, #-64]
    stp x9, x9, [x29, #-48]
    sub x9, x29, #96
    sub x10, x29, #40
    stp x25, x9, [x29, #-32]
    stp x10, xzr, [x29, #-16]
    sub x0, x29, #32
.endm

.macro extension_adapter entry, resume, arity, jit
    .globl \entry
    HIDDEN(\entry)
\entry:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    .if \jit
    sub sp, sp, #(96 + ((\arity + 1) / 2) * 16)
    ldr x16, [x20, #CL_FUNCTION_CODE_OBJECT]
    ldr x16, [x16, #CL_CODE_NATIVE_FUNCTION_TARGETS]
    .if \arity
    sub x8, x29, #(96 + \arity * 8)
    .endif
    .if \arity >= 2
    stp x0, x1, [x8]
    .elseif \arity == 1
    str x0, [x8]
    .endif
    .if \arity >= 4
    stp x2, x3, [x8, #16]
    .elseif \arity == 3
    str x2, [x8, #16]
    .endif
    .if \arity >= 6
    stp x4, x5, [x8, #32]
    .elseif \arity == 5
    str x4, [x8, #32]
    .endif
    .if \arity == 7
    str x6, [x8, #48]
    .endif
    .if \arity
    mov x1, x8
    .endif
    .else
    sub sp, sp, #96
    ldr x16, [x24, #CL_CODE_NATIVE_FUNCTION_TARGETS]
    .if \arity
    add x1, x29, #16
    .endif
    .endif

    init_extension_context
    .if \arity >= 2
    add x2, x1, #8
    .endif
    .if \arity >= 3
    add x3, x1, #16
    .endif
    .if \arity >= 4
    add x4, x1, #24
    .endif
    .if \arity >= 5
    add x5, x1, #32
    .endif
    .if \arity >= 6
    add x6, x1, #40
    .endif
    .if \arity >= 7
    add x7, x1, #48
    .endif
    blr x16
    .globl \resume
    HIDDEN(\resume)
\resume:
    ldr x0, [x0]                // Resolve while the handle is still live.
    cmp x0, #3
    b.eq Lnative_exception
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
.endm

#define CL_NATIVE_ADAPTER_ARITY(n) extension_adapter SYM(cl_interpreter_to_extension##n), SYM(cl_resume_interpreter_from_extension##n), n, 0
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY
#define CL_NATIVE_ADAPTER_ARITY(n) extension_adapter SYM(cl_jit_to_extension##n), SYM(cl_resume_jit_from_extension##n), n, 1
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY

Lnative_exception:
    // Keep the adapter record intact. Fixed calls can leave the callable
    // in x23, so the exception path reloads dispatch from the thread (x25).
    mov x21, x29
    b SYM(cl_propagate_adapter_exception)
.globl SYM(cl_native_adapters_end)
HIDDEN(SYM(cl_native_adapters_end))
SYM(cl_native_adapters_end):

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
