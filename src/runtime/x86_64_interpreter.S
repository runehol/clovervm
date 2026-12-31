#include "interpreter_offsets.h"

#if defined(__APPLE__)
#define SYM(name) _##name
#define HIDDEN(name) .private_extern name
#else
#define SYM(name) name
#define HIDDEN(name) .hidden name
#endif

// Successful reservation only. Keep live dispatch on the managed stack
// until stack limits, failure recovery and native entry are in place.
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

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
