// C in a game: nds.h is all of libnds, and a list from Blood comes as a pointer and a count.
#include <nds.h>

ITCM_CODE u32 suite_mix(const u16 *a, u32 count, u16 *out, u32 room) {
    u32 n = count < room ? count : room, sum = 0;
    for (u32 i = 0; i < n; i++) sum += out[i] = a[i] ^ 0x5A5A;
    return sum;
}
