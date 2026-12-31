#if defined(__APPLE__)
#define SYM(name) _##name
#else
#define SYM(name) name
#endif

// Record the six preserve_none arguments and the machine continuation at
// each boundary inside the simulated interpreter activation.
.text
#if defined(__aarch64__)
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
#define TAIL b
#elif defined(__x86_64__)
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
#define TAIL jmp
#endif

.p2align 2
.globl SYM(cl_probe_start)
SYM(cl_probe_start):
    // Keep the genuine return in the interpreter record. Give the C++
    // handler a distinct return PC without issuing another machine call.
#if defined(__aarch64__)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    adr x30, SYM(cl_probe_marker)
#else
    pushq %rbp
    movq %rsp, %rbp
    leaq SYM(cl_probe_marker)(%rip), %r11
    pushq %r11
#endif
    snapshot 0
    TAIL SYM(cl_probe_opcode)

.globl SYM(cl_probe_reserve)
SYM(cl_probe_reserve):
    snapshot 72
    TAIL SYM(cl_probe_binder)

.globl SYM(cl_probe_transfer)
SYM(cl_probe_transfer):
    snapshot 144
#if defined(__aarch64__)
    ldp x29, x30, [sp], #16
    mov x0, x20
#else
    addq $8, %rsp  // Discard the synthetic marker.
    popq %rbp
    movq %r12, %rax
#endif
    ret

#if defined(__aarch64__)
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
#endif

.globl SYM(cl_probe_marker)
#if defined(__ELF__)
.hidden cl_probe_marker
#endif
SYM(cl_probe_marker):
#if defined(__aarch64__)
    brk #0
#else
    ud2
#endif

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
