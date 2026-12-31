#if defined(__APPLE__)
#define SYM(name) _##name
#else
#define SYM(name) name
#endif

.text
.p2align 2
// preserve_none supplies x20 (function), x21 (eight padded arguments),
// x23 (entry) and x25 (thread). Forward the C++ caller's FP and LR.
.globl SYM(cl_test_enter_jit)
SYM(cl_test_enter_jit):
    ldp x0, x1, [x21]
    ldp x2, x3, [x21, #16]
    ldp x4, x5, [x21, #32]
    ldp x6, x7, [x21, #48]
    br x23

// Guard tests return a sentinel instead of reconstructing Python state.
// x21 already points at the recovery frame. x29 still identifies the link.
.globl SYM(cl_test_guard_exit)
SYM(cl_test_guard_exit):
    mov sp, x29
    ldp x29, x30, [sp], #16
    b SYM(cl_test_guard_result)

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
