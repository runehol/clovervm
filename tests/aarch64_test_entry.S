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

// Model a framed JIT caller with no live managed roots across the call.
// x20 is the function, x21 the argument array, x22 the total padded bytes,
// x23 the adapter and x25 the thread. Reserve only the overflow at call time.
.globl SYM(cl_test_call_interpreted)
SYM(cl_test_call_interpreted):
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #16
    ldp x0, x1, [x21]
    ldp x2, x3, [x21, #16]
    ldp x4, x5, [x21, #32]
    ldp x6, x7, [x21, #48]
    subs x9, x22, #64
    b.ls 2f
    sub sp, sp, x9
    add x10, x21, #64
    mov x11, sp
1:
    ldp x12, x13, [x10], #16
    stp x12, x13, [x11], #16
    subs x9, x9, #16
    b.ne 1b
2:
    mov x24, xzr
    mov x9, sp
    stur x9, [x29, #-16]        // The adapter must restore this exact SP.
    blr x23
    ldur x9, [x29, #-16]
    cmp sp, x9
    b.eq 3f
    mov x0, #2                  // Value::not_present() on extent mismatch
3:
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

// Return a marker without a pending exception or a usable LR.
.globl SYM(cl_test_marker_without_lr)
SYM(cl_test_marker_without_lr):
    mov x16, x30
    mov x30, xzr
    mov x0, #3
    ret x16

// Guard tests return a sentinel instead of reconstructing Python state.
// Skip the transition program and return via the compiled frame record.
.globl SYM(cl_test_guard_exit)
SYM(cl_test_guard_exit):
    mov sp, x29
    ldp x29, x30, [sp], #16
    b SYM(cl_test_guard_result)

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
