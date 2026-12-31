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
// Strip authentication from a copy of the saved LR. XPACLRI is a hint
// without pointer authentication. Leave the live return address intact.
.globl SYM(cl_strip_return_pc)
HIDDEN(SYM(cl_strip_return_pc))
SYM(cl_strip_return_pc):
    mov x9, x30
    mov x30, x0
    hint #7  // xpaclri
    mov x0, x30
    mov x30, x9
    ret

// Live dispatch stays on the managed stack until native walking and
// failure recovery are in place.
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

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
