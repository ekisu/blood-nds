// What no check of Blood's can stop: an instruction and an address that the processor refuses.
#include <nds.h>

void faults_make(u32 kind) {
    if (kind == 0) asm volatile("udf #0");
    else *(vu32 *)0xF0000000 = 1;
}
