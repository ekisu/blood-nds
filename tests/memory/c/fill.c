// Everything malloc has, and more fast memory than the runtime leaves in its first size.
#include <nds.h>
#include <stdlib.h>

#define WORDS 256
typedef struct Block { struct Block *next; u32 words[WORDS]; } Block;
static Block *blocks;
#define FAST 600 // tests/run also tries other sizes
DTCM_BSS static vu32 fast[FAST];

void memory_fast(void) { for (u32 i = 0; i < FAST; i++) fast[i] = (u32)fast + i; }
u32 memory_fast_wrong(void) {
    u32 wrong = 0;
    for (u32 i = 0; i < FAST; i++) wrong += fast[i] != (u32)fast + i;
    return wrong;
}
// How many KB there were.
u32 memory_fill(void) {
    u32 count = 0;
    for (Block *b; (b = malloc(sizeof(*b))); count++) {
        for (u32 i = 0; i < WORDS; i++) b->words[i] = (u32)b + i;
        b->next = blocks;
        blocks = b;
    }
    return count * sizeof(Block) / 1024;
}
u32 memory_wrong(void) {
    u32 wrong = 0;
    for (Block *b = blocks; b; b = b->next) for (u32 i = 0; i < WORDS; i++) wrong += b->words[i] != (u32)b + i;
    return wrong;
}
