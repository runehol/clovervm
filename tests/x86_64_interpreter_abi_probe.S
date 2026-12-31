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
    leaq SYM(cl_probe_frames)+\offset(%rip), %r11
    movq %r12, 0(%r11)
    movq %r13, 8(%r11)
    movq %r14, 16(%r11)
    movq %r15, 24(%r11)
    movq %rdi, 32(%r11)
    movq %rsi, 40(%r11)
    movq %rsp, 48(%r11)
    movq %rbp, 56(%r11)
    movq (%rsp), %r10
    movq %r10, 64(%r11)
.endm

.p2align 2
.macro start_frame
    // Keep the genuine return in the interpreter record. Give the C++
    // handler a distinct return PC without issuing another machine call.
    pushq %rbp
    movq %rsp, %rbp
    leaq SYM(cl_probe_marker)(%rip), %r11
    pushq %r11
    snapshot 0
.endm

.globl SYM(cl_probe_start)
SYM(cl_probe_start):
    start_frame
    jmp SYM(cl_probe_opcode)

.globl SYM(cl_probe_reserve)
SYM(cl_probe_reserve):
    snapshot 72
    jmp SYM(cl_probe_binder)

.globl SYM(cl_probe_transfer)
SYM(cl_probe_transfer):
    snapshot 144
    addq $8, %rsp  // Discard the synthetic marker.
    popq %rbp
    movq %r12, %rax
    ret

// The probe's thread argument points at the selected reservation entry.
// Branch with all six arguments intact and the simulated frame installed.
.globl SYM(cl_probe_start_reservation)
SYM(cl_probe_start_reservation):
    start_frame
    // Seed the two possible nonempty return slots in the SysV red zone.
    // Copying the marker into either slot would overwrite the sentinel.
    movq $-1, -16(%rsp)
    movq $-1, -32(%rsp)
    jmp *(%rsi)

// Link the real stubs against distinct probe endpoints. Return the address
// of the binder reached, independently of the six arguments we snapshot.
.macro probe_binder name
    .globl \name
#if defined(__ELF__)
    .hidden \name
#endif
\name:
    leaq \name(%rip), %rax
    jmp L_probe_reserved
.endm

#define CL_RESERVATION(entry, binder) probe_binder SYM(binder)
#define CL_IMPLICIT_RESERVATION CL_RESERVATION
#include "runtime/call_reservation.def"
#undef CL_IMPLICIT_RESERVATION
#undef CL_RESERVATION

L_probe_reserved:
    // The round trip uses the null cache of a prepared call.
    testq %rdi, %rdi
    jz SYM(cl_probe_bind_arguments)
    snapshot 72
    movq %rbp, %rsp
    popq %rbp
    ret

// The outer test caller records SP at the instant the production return
// lands, before releasing its own argument area. Nested calls exercise
// cl_interpreter_call and its real resume continuation.
.globl SYM(cl_probe_round_trip)
SYM(cl_probe_round_trip):
    pushq %rbp
    movq %rsp, %rbp
    movl CL_FUNCTION_ARGUMENT_BYTES(%r12), %ecx
    subq %rcx, %rsp
    movq %rsp, %r13
    call SYM(cl_interpreter_enter)
    snapshot 144
    leave
    ret

// Stand in for the VM's C++ endpoints. Record machine state before any
// compiler prologue and tail-jump through the probe thread's callbacks.
.globl SYM(op_enter_interpreter)
SYM(op_enter_interpreter):
    snapshot 0
    jmp *(%rsi)

.globl SYM(op_resume_interpreter)
SYM(op_resume_interpreter):
    snapshot 72
    jmp *8(%rsi)

.globl SYM(cl_probe_marker)
#if defined(__ELF__)
.hidden cl_probe_marker
#endif
SYM(cl_probe_marker):
    ud2

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
