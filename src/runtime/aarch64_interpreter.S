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

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
