@ .s goes straight to the assembler.
    .syntax unified
    .section .text.plain, "ax", %progbits
    .global plain
    .type plain, %function
plain:
    mov r0, #11
    bx lr

    .section .text.bytes, "ax", %progbits
    .global bytes
    .type bytes, %function
bytes:
    ldr r0, =value
    ldrb r0, [r0]
    bx lr
    .ltorg
    .section .rodata.value, "a", %progbits
value:
    .incbin "value.bin"
