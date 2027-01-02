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
// Leave the return slot untouched. Binding cannot walk the stack or
// return through this slot. The call stub discards it before call.
.macro reserve entry, binder
    .globl \entry
    HIDDEN(\entry)
\entry:
    movl CL_FUNCTION_ARGUMENT_BYTES(%r15), %eax
    subq %rax, %rsp
    jmp \binder
.endm

.macro reserve_implicit entry, binder
    .globl \entry
    HIDDEN(\entry)
\entry:
    movl CL_FUNCTION_ARGUMENT_BYTES(%r15), %eax
    subq %rax, %rsp
    leaq 8(%rsp), %r14
    jmp \binder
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
    // Keep the unused return slot below the vector until cl_interpreter_call.
    .if \arity
    movsbq 2(%r14), %rax
    .if \arity <= 2
    leaq -16(%rsp), %rsp
    .else
    leaq -32(%rsp), %rsp
    .endif
    movq (%r13,%rax,8), %rcx
    movq %rcx, 8(%rsp)
    .if \arity >= 2
    movq -8(%r13,%rax,8), %rcx
    movq %rcx, 16(%rsp)
    .endif
    .if \arity >= 3
    movq -16(%r13,%rax,8), %rcx
    movq %rcx, 24(%rsp)
    .endif
    .if \arity == 4
    movq -24(%r13,%rax,8), %rcx
    movq %rcx, 32(%rsp)
    .endif
    .endif
    leaq 5(%r14), %rax
    movq %rax, -8(%r13)
    movq %r15, %r12
    leaq 8(%rsp), %r13
    jmp SYM(cl_interpreter_call)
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
    pushq %rbp
    movq %rsp, %rbp
    movl CL_CODE_ARGUMENT_BYTES(%rdi), %ecx
    subq %rcx, %rsp
    movq %r12, (%rsp)
    testq %r14, %r14
    jz 2f
1:
    movq -8(%r13,%r14,8), %rcx
    movq %rcx, (%rsp,%r14,8)
    decq %r14
    jnz 1b
2:
    xorl %r12d, %r12d
    call SYM(cl_interpreter_enter)
\continuation:
    movq %rbp, %rsp
    popq %rbp
    ret
.endm

native_entry SYM(cl_outermost_entry), SYM(cl_outermost_return)
native_entry SYM(cl_recursive_entry), SYM(cl_recursive_return)

.macro restore_interpreter_stack
    movl CL_CODE_BELOW_FP_SLOTS(%rdi), %ecx
    negq %rcx
    leaq (%rbp,%rcx,8), %rsp
    leaq SYM(cl_interpreter_marker)(%rip), %r11
    pushq %r11
.endm

// The second musttail supplies the tagged function and bound vector.
// The instruction after the machine call identifies an interpreted caller.
.globl SYM(cl_interpreter_call)
HIDDEN(SYM(cl_interpreter_call))
SYM(cl_interpreter_call):
    addq $8, %rsp                 // Discard the unused binder return slot.
    movq CL_FUNCTION_CODE_OBJECT(%r12), %rdi
    call *CL_CODE_CALL_ENTRY(%rdi)
.globl SYM(cl_interpreter_resume)
HIDDEN(SYM(cl_interpreter_resume))
SYM(cl_interpreter_resume):
    movq %rax, %r12
    movq %rbp, %r13
    movq -16(%rbp), %rdi
    restore_interpreter_stack
    jmp SYM(op_resume_interpreter)

// The handler PC is explicit. Preserve the catching frame's incoming link.
.globl SYM(cl_interpreter_catch)
HIDDEN(SYM(cl_interpreter_catch))
SYM(cl_interpreter_catch):
    // Only skipped machine calls have shadow entries. The synthetic
    // dispatch marker and the catching frame's own return are excluded.
    testq %r12, %r12
    jz 2f
    xorl %eax, %eax
    rdsspq %rax                   // Leaves zero when shadow stacks are off.
    testq %rax, %rax
    jz 2f
    movq %r12, %rcx
1:
    movl $255, %eax
    cmpq %rax, %rcx
    cmovbq %rcx, %rax
    incsspq %rax                  // Only the low eight bits are consumed.
    subq %rax, %rcx
    jnz 1b
2:
    movq %r13, %rbp
    restore_interpreter_stack
    jmp SYM(op_dispatch_catch)

// Adopt the vector above the machine record. The C++ Enter handler
// initializes the ordinary slots and continuation pair before polling.
.globl SYM(cl_interpreter_enter)
HIDDEN(SYM(cl_interpreter_enter))
SYM(cl_interpreter_enter):
    pushq %rbp
    movq %rsp, %rbp
    movl CL_CODE_BELOW_FP_SLOTS(%rdi), %ecx
    negq %rcx
    leaq (%rbp,%rcx,8), %rsp
    movq %rdi, -16(%rbp)
    movq $2, -8(%rbp)            // Value::not_present()
    movq %rbp, %r13
    leaq SYM(cl_interpreter_marker)(%rip), %r11
    pushq %r11
    jmp SYM(op_enter_interpreter)

// Leave the arguments in place. The caller restores its own stack extent.
.globl SYM(cl_interpreter_return)
HIDDEN(SYM(cl_interpreter_return))
SYM(cl_interpreter_return):
    movq %r12, %rax
    movq %rbp, %rsp
    popq %rbp
    ret

.globl SYM(cl_interpreter_marker)
HIDDEN(SYM(cl_interpreter_marker))
SYM(cl_interpreter_marker):
    ud2

// System V passes the thread in rdi and the first five values in registers.
// Preserve the thread in r12 for both interpreter resume and unwinding.
.macro intrinsic_adapter entry, resume, arity
    .globl \entry
    HIDDEN(\entry)
\entry:
    pushq %rbp
    movq %rsp, %rbp
    movq CL_CODE_NATIVE_FUNCTION_TARGETS(%rdi), %r11
    movq %rsi, %r12
    movq %rsi, %rdi
    .if \arity >= 1
    movq 16(%rbp), %rsi
    .endif
    .if \arity >= 2
    movq 24(%rbp), %rdx
    .endif
    .if \arity >= 3
    movq 32(%rbp), %rcx
    .endif
    .if \arity >= 4
    movq 40(%rbp), %r8
    .endif
    .if \arity >= 5
    movq 48(%rbp), %r9
    .endif
    // Keep rsp aligned for call. Only the original vector is live on return.
    .if \arity == 7
    pushq 64(%rbp)
    .elseif \arity == 6
    leaq -8(%rsp), %rsp
    .endif
    .if \arity >= 6
    pushq 56(%rbp)
    .endif
    call *%r11
    .globl \resume
    HIDDEN(\resume)
\resume:
    movq %r12, %rsi
    cmpq $3, %rax                // Value::exception_marker()
    je Lnative_exception
    .if \arity >= 6
    movq %rbp, %rsp
    .endif
    popq %rbp
    ret
.endm

// The bound vector above the frame record already contains the writable
// cells. Pass their addresses, including for the two stack arguments.
.macro extension_adapter entry, resume, arity
    .globl \entry
    HIDDEN(\entry)
\entry:
    pushq %rbp
    movq %rsp, %rbp
    subq $96, %rsp
    movq CL_CODE_NATIVE_FUNCTION_TARGETS(%rdi), %r11
    movq %rsi, %r12

    // Seven local handles and the overflow link start as Value::not_present().
    movl $2, %eax
    movq %rax, %xmm0
    punpcklqdq %xmm0, %xmm0
    movdqa %xmm0, -96(%rbp)
    movdqa %xmm0, -80(%rbp)
    movdqa %xmm0, -64(%rbp)
    movdqa %xmm0, -48(%rbp)

    // clover_context {thread, next, end, current_chunk}
    movq %r12, -32(%rbp)
    leaq -96(%rbp), %rax
    movq %rax, -24(%rbp)
    leaq -40(%rbp), %rax
    movq %rax, -16(%rbp)
    movq $0, -8(%rbp)
    leaq -32(%rbp), %rdi

    .if \arity >= 1
    leaq 16(%rbp), %rsi
    .endif
    .if \arity >= 2
    leaq 24(%rbp), %rdx
    .endif
    .if \arity >= 3
    leaq 32(%rbp), %rcx
    .endif
    .if \arity >= 4
    leaq 40(%rbp), %r8
    .endif
    .if \arity >= 5
    leaq 48(%rbp), %r9
    .endif
    .if \arity == 7
    leaq 64(%rbp), %rax
    pushq %rax
    .elseif \arity == 6
    subq $8, %rsp                // Align before pushing the sixth handle.
    .endif
    .if \arity >= 6
    leaq 56(%rbp), %rax
    pushq %rax
    .endif
    call *%r11
    .globl \resume
    HIDDEN(\resume)
\resume:
    movq (%rax), %rax            // Resolve before releasing the handle cells.
    movq %r12, %rsi
    cmpq $3, %rax
    je Lnative_exception
    movq %rbp, %rsp
    popq %rbp
    ret
.endm

.globl SYM(cl_native_adapters_begin)
HIDDEN(SYM(cl_native_adapters_begin))
SYM(cl_native_adapters_begin):
#define CL_NATIVE_ADAPTER_ARITY(n) intrinsic_adapter SYM(cl_interpreter_to_intrinsic##n), SYM(cl_resume_interpreter_from_intrinsic##n), n
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY

#define CL_NATIVE_ADAPTER_ARITY(n) extension_adapter SYM(cl_interpreter_to_extension##n), SYM(cl_resume_interpreter_from_extension##n), n
#include "runtime/native_adapter_arity.def"
#undef CL_NATIVE_ADAPTER_ARITY

Lnative_exception:
    movq %rbp, %r13
    // Restore C++ entry alignment without disturbing the FP/return PC pair.
    // The handler tail-transfers to catch and never returns through this slot.
    leaq -8(%rbp), %rsp
    jmp SYM(cl_propagate_adapter_exception)
.globl SYM(cl_native_adapters_end)
HIDDEN(SYM(cl_native_adapters_end))
SYM(cl_native_adapters_end):

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
