// .S goes through the C preprocessor, with the flags of C.
#include "shared.h"
#if !defined(ARM9) || !defined(__ASSEMBLER__) || defined(__thumb__)
#error "expected ARM code for the ARM9"
#endif
    .syntax unified
    .section .text.shared, "ax", %progbits
    .global shared
    .type shared, %function
shared:
    mov r0, #SHARED
    bx lr

// A name that tools/llvm/fast.blood moves to fast memory, and what it reads from there.
    .section .text.span, "ax", %progbits
    .global table
    .type table, %function
table:
span:
    ldr r0, =values
    ldr r0, [r0]
    bx lr
    .ltorg
    .section .rodata.values, "a", %progbits
    .balign 4
values:
// Nobody can see this .include without assembling the file.
.macro bring what, name
    .in\what "\name"
.endm
    bring clude, table.inc
