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
.globl SYM(cl_probe_start)
SYM(cl_probe_start):
    // Keep the genuine return in the interpreter record. Give the C++
    // handler a distinct return PC without issuing another machine call.
    pushq %rbp
    movq %rsp, %rbp
    leaq SYM(cl_probe_marker)(%rip), %r11
    pushq %r11
    snapshot 0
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

.globl SYM(cl_probe_marker)
#if defined(__ELF__)
.hidden cl_probe_marker
#endif
SYM(cl_probe_marker):
    ud2

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
