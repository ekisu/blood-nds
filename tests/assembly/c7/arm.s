    .syntax unified
    .arm
    .section .text.large, "ax", %progbits
    .global large
    .type large, %function
large:
    .include "table.inc"
    bx lr
