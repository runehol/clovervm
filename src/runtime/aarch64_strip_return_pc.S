#if defined(__APPLE__)
#define SYM(name) _##name
#define HIDDEN(name) .private_extern name
#else
#define SYM(name) name
#define HIDDEN(name) .hidden name
#endif

.text
.p2align 2
// Strip authentication from a copy of the saved LR. XPACLRI is a hint
// without pointer authentication. Leave the live return address intact.
.globl SYM(cl_strip_return_pc)
HIDDEN(SYM(cl_strip_return_pc))
SYM(cl_strip_return_pc):
    mov x9, x30
    mov x30, x0
    hint #7  // xpaclri
    mov x0, x30
    mov x30, x9
    ret

#if defined(__ELF__)
.section .note.GNU-stack,"",%progbits
#endif
