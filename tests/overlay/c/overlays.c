// Two overlays, each with code and a table in ITCM and data in DTCM, and what both use beside them.
#include "nds_overlay.h"

#define BASE_FILL 5000 // words: tests/overlays fills the ITCM of this one to the last
#define KEPT 500
DTCM_BSS static u32 kept[KEPT]; // more than the first size of the data of every part
ITCM_CODE __attribute__((noinline)) static u32 both(u32 n) { return n * 2 + 1; }

NDS_OVERLAY_ITCM_DATA(base) static vu32 base_table[BASE_FILL] = {[0] = 11, [BASE_FILL - 1] = 13};
NDS_OVERLAY_DTCM_DATA(base) static vu32 base_data[2048] = {[0] = 17, [2047] = 19}; // all of it
NDS_OVERLAY_CODE(base) static u32 base_run(void) {
    if (base_table[0] != 11 || base_table[BASE_FILL - 1] != 13) return 1;
    if (base_data[0] != 17 || base_data[2047] != 19) return 2;
    for (u32 i = 1; i < 2047; i++) if (base_data[i]) return 3;
    for (u32 i = 0; i < 2048; i++) base_data[i] = ~i;
    base_table[0] = base_table[BASE_FILL - 1] = 0;
    return both(5) == 11 ? 0 : 4;
}

NDS_OVERLAY_ITCM_DATA(high) static vu32 high_table[7000] = {[0] = 23, [6999] = 29};
// Only zeros, in a section without bytes: loading must still clear it.
__asm__(".section .overlay.high.dtcm.zeros,\"aw\",%nobits\n.balign 32\nhigh_zeros: .space 4096\n.previous");
extern vu32 high_zeros[1024];
NDS_OVERLAY_CODE(high) static u32 high_run(void) {
    if (high_table[0] != 23 || high_table[6999] != 29) return 11;
    for (u32 i = 0; i < 1024; i++) if (high_zeros[i]) return 12;
    for (u32 i = 0; i < 1024; i++) high_zeros[i] = i + 1;
    high_table[0] = high_table[6999] = 0;
    return both(7) == 15 ? 0 : 13;
}

void overlays_load(u32 which) { nds_overlay_load(which); }
u32 overlays_run(u32 which) {
    // Both in the same place, or there is nothing to test.
    if ((u32)base_data != ((u32)high_zeros & ~31)) return 21;
    return which == NDS_OVERLAY_base ? base_run() : high_run();
}
void overlays_keep(void) { for (u32 i = 0; i < KEPT; i++) kept[i] = i * 3 + 1; }
u32 overlays_kept(void) {
    u32 wrong = 0;
    for (u32 i = 0; i < KEPT; i++) wrong += ((vu32 *)kept)[i] != i * 3 + 1;
    return wrong;
}
