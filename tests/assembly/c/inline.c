// C is kept between games, but not when the assembler brings in a file.
__asm__(".section .text.inlined, \"ax\", %progbits\n.global inlined\n.type inlined, %function\ninlined:\n.INCLUDE \"../c/inline.inc\"\n bx lr\n.text\n");
