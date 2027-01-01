// For a game's C, with overlays in nds.toml: parts that never run together share the same fast memory.
// See docs/overlays.md.
#pragma once
#include <nds.h>

#include "config.h" // generated: NDS_OVERLAYS
#ifndef NDS_OVERLAYS
#error "nds_overlay.h needs overlays in nds.toml"
#endif

#define NDS_OVERLAY_TEXT_(x) #x
#define NDS_OVERLAY_TEXT(x) NDS_OVERLAY_TEXT_(x)
#define NDS_OVERLAY_SECTION(name, kind) __section__(".overlay." name "." kind "." NDS_OVERLAY_TEXT(__LINE__))
// ARM code in ITCM, tables in ITCM, and data in DTCM. `name` is as in nds.toml.
#define NDS_OVERLAY_CODE(name) __attribute__((noinline, NDS_OVERLAY_SECTION(#name, "itcm.text")))
#define NDS_OVERLAY_ITCM_DATA(name) __attribute__((NDS_OVERLAY_SECTION(#name, "itcm.data")))
#define NDS_OVERLAY_DTCM_DATA(name) __attribute__((NDS_OVERLAY_SECTION(#name, "dtcm.data")))

// NDS_OVERLAY_high for "high"
#define NDS_OVERLAY_ID_(name) NDS_OVERLAY_##name,
enum { NDS_OVERLAYS(NDS_OVERLAY_ID_) NDS_OVERLAY_COUNT };

#ifdef __cplusplus
extern "C" {
#endif
// Replaces what the last one left and gives this one's data its first values again. None is there when the
// program begins. Nothing of an overlay may be running or in use, not even by an interrupt or a thread.
void nds_overlay_load(u32 which);
#ifdef __cplusplus
}
#endif
