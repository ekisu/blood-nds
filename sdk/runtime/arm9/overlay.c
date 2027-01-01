// Brings one overlay into the fast memory that all of them share. Only in games with overlays in nds.toml.
#include <string.h>

#include "runtime.h"
#include "nds_overlay.h"

typedef struct { const void *image; u32 bytes; } Image;
// From the linker script that tools/build/overlay.blood writes: for each overlay, ITCM and then DTCM.
typedef struct {
#if NDS_OVERLAY_ITCM_BYTES
    Image itcm;
#endif
#if NDS_OVERLAY_DTCM_BYTES
    Image dtcm;
#endif
} Overlay;
extern const Overlay nds_overlay_table[];
extern u8 nds_overlay_itcm[], nds_overlay_dtcm[];

// Without bytes of its own, a section with only zeros would not be in the ROM and its memory would keep
// what the last overlay left. An empty one of this type is enough.
#define HAS_IMAGE(name, memory, flags) __asm__(".section .overlay." #name "." memory ".nds_image,\"" flags "\",%progbits\n.previous");
#if NDS_OVERLAY_ITCM_BYTES
#define ITCM_IMAGE(name) HAS_IMAGE(name, "itcm", "ax")
NDS_OVERLAYS(ITCM_IMAGE)
#endif
#if NDS_OVERLAY_DTCM_BYTES
#define DTCM_IMAGE(name) HAS_IMAGE(name, "dtcm", "aw")
NDS_OVERLAYS(DTCM_IMAGE)
#endif

void nds_overlay_load(u32 which) {
    if (which >= NDS_OVERLAY_COUNT) stop("there is no such overlay", "nds_overlay_load");
    const Overlay *o = &nds_overlay_table[which];
#if NDS_OVERLAY_ITCM_BYTES
    memcpy(nds_overlay_itcm, o->itcm.image, o->itcm.bytes);
#endif
#if NDS_OVERLAY_DTCM_BYTES
    memcpy(nds_overlay_dtcm, o->dtcm.image, o->dtcm.bytes);
#endif
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" ::"r"(0) : "memory"); // wait for the writes before code there runs
}
