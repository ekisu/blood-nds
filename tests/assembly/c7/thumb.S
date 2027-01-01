#if !defined(ARM7) || !defined(__thumb__)
#error "expected the flags of the ARM7"
#endif
    .syntax unified
    .thumb
    .section .text.small, "ax", %progbits
    .global small
    .type small, %function
    .thumb_func
small:
    movs r0, #66
    bx lr
