#include "interpreter_offsets.h"

#if defined(__APPLE__)
#define SYM(name) _##name
#else
#define SYM(name) name
#endif

// Record the six preserve_none arguments and the machine continuation at
// each boundary inside the simulated interpreter activation.
.text
.macro snapshot offset
#if defined(__APPLE__)
    adrp x9, _cl_probe_frames@PAGE
    add x9, x9, _cl_probe_frames@PAGEOFF
#else
    adrp x9, cl_probe_frames
    add x9, x9, :lo12:cl_probe_frames
#endif
    add x9, x9, #\offset
    stp x20, x21, [x9]
    stp x22, x23, [x9, #16]
    stp x24, x25, [x9, #32]
    mov x10, sp
    stp x10, x29, [x9, #48]
    str x30, [x9, #64]
.endm

.p2align 2
.macro start_frame
    // Keep the genuine return in the interpreter record. Give the C++
    // handler a distinct return PC without issuing another machine call.
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    adr x30, SYM(cl_probe_marker)
    snapshot 0
.endm

.globl SYM(cl_probe_start)
SYM(cl_probe_start):
    start_frame
    b SYM(cl_probe_opcode)

.globl SYM(cl_probe_reserve)
SYM(cl_probe_reserve):
    snapshot 72
    b SYM(cl_probe_binder)

.globl SYM(cl_probe_transfer)
SYM(cl_probe_transfer):
    snapshot 144
    ldp x29, x30, [sp], #16
    mov x0, x20
    ret

// The probe's thread argument points at the selected reservation entry.
// Branch with all six arguments intact and the simulated frame installed.
.globl SYM(cl_probe_start_reservation)
SYM(cl_probe_start_reservation):
    start_frame
    ldr x9, [x25]
    br x9

// Link the real stubs against distinct probe endpoints. Return the address
// of the binder reached, independently of the six arguments we snapshot.
.macro probe_binder name
    .globl \name
#if defined(__ELF__)
    .hidden \name
#endif
\name:
    adr x0, \name
    b L_probe_reserved
.endm

#define CL_RESERVATION(entry, binder) probe_binder SYM(binder)
#define CL_IMPLICIT_RESERVATION CL_RESERVATION
#include "runtime/call_reservation.def"
#undef CL_IMPLICIT_RESERVATION
#undef CL_RESERVATION

L_probe_reserved:
    // The round trip uses the null cache of a prepared call.
    cbnz x24, 1f
    b SYM(cl_probe_bind_arguments)
1:
    snapshot 72
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

// Compare the code address even when the handler signs its saved LR.
// XPACLRI acts on a copy and is a hint on cores without pointer auth.
.globl SYM(cl_probe_return_pc)
SYM(cl_probe_return_pc):
    mov x9, x30
    mov x30, x0
    hint #7  // xpaclri
    mov x0, x30
    mov x30, x9
    ret

// The outer test caller records SP at the instant the production return
// lands, before releasing its own argument area. Nested calls exercise
// cl_interpreter_call and its real resume continuation.
.globl SYM(cl_probe_round_trip)
SYM(cl_probe_round_trip):
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr w10, [x20, #CL_FUNCTION_ARGUMENT_BYTES]
    sub sp, sp, x10
    mov x21, sp
    bl SYM(cl_interpreter_enter)
    snapshot 144
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

// Stand in for the VM's C++ endpoints. Record machine state before any
// compiler prologue and tail-jump through the probe thread's callbacks.
.globl SYM(op_enter_interpreter)
SYM(op_enter_interpreter):
    snapshot 0
    ldr x9, [x25]
    br x9

.globl SYM(op_resume_interpreter)
SYM(op_resume_interpreter):
    snapshot 72
    ldr x9, [x25, #8]
    br x9

.globl SYM(cl_probe_marker)
#if defined(__ELF__)
.hidden cl_probe_marker
#endif
SYM(cl_probe_marker):
    brk #0

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
