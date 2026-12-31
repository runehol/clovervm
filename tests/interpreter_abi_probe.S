#if defined(__APPLE__)
#define SYM(name) _##name
#else
#define SYM(name) name
#endif

// Record the six preserve_none arguments and the machine continuation at
// each boundary. Never take a frame or consume the caller's return here.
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
    mov x0, x20
#else
    movq %r12, %rax
#endif
    ret

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
