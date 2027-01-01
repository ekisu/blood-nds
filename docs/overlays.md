# Overlays in fast memory

An ARM9 program has 32 KB of ITCM for code and 16 KB of DTCM for data and the stack. When two parts
of a game each need most of it and never run together, they can take turns in the same bytes. The
images of all of them stay in main RAM, and the game copies one at a time.

A video player with two decoders is the case this was made for: each decoder wants 28 KB of ITCM and
up to 8 KB of DTCM, and a video uses just one. A game that fits should use `ITCM_CODE` and `DTCM_DATA`
instead, as in [Your own C](../README.md#your-own-c).

## Setting it up

In `nds.toml`, name the overlays and say how many bytes they share:

```toml
overlays = ["base", "high"]
overlay_itcm_bytes = 28800
overlay_dtcm_bytes = 8192
```

| Setting | Takes |
| --- | --- |
| `overlays` | 1 to 8 names of `a-z 0-9 _`, up to 24 characters, starting with a letter |
| `overlay_itcm_bytes` | A multiple of 32, up to 30720. Leave it out for overlays without code or tables in ITCM. |
| `overlay_dtcm_bytes` | A multiple of 32, up to 10240. Leave it out for overlays without data in DTCM. |

Each overlay may use all of both. Without `overlays`, nothing in a ROM changes.

In the game's `c/`, say where each thing goes:

```c
#include "nds_overlay.h"

NDS_OVERLAY_ITCM_DATA(high) static const u16 weights[64] = {1, 2, 3};
NDS_OVERLAY_DTCM_DATA(high) static s16 block[256];
NDS_OVERLAY_CODE(high) static void high_block(void) { block[0] += weights[2]; }

void player_start(u32 high) {
    nds_overlay_load(high ? NDS_OVERLAY_high : NDS_OVERLAY_base);
    if (high) high_block();
}
```

`NDS_OVERLAY_CODE` is for functions, `NDS_OVERLAY_ITCM_DATA` for tables beside them and
`NDS_OVERLAY_DTCM_DATA` for data. `NDS_OVERLAY_high` is the number of `high`, from 0 in the order of
`nds.toml`. Blood calls a function of yours, such as `player_start`.

Assembly uses the sections directly: `.overlay.high.itcm` and `.overlay.high.dtcm`, or any name that
goes on from there with a dot, as in `.section .overlay.high.itcm.idct,"ax",%progbits`. A suffix of
its own lets the linker drop what nothing uses.

## Loading one

- No overlay is there when the program begins. Until the first `nds_overlay_load`, a call or a read
  finds anything.
- Each load gives the overlay's data its first values again, zeros included, even when it is the same
  overlay. What must last goes in main RAM or in `DTCM_DATA`.
- Load only when nothing of the last overlay is running or in use: not by an interrupt, not by another
  thread, and not by the function that loads. Mask an interrupt that uses an overlay around the load.
- It costs a copy of that overlay's bytes, so do it between levels or videos, not in each frame.
- As with the rest of ITCM and DTCM, DMA and the ARM7 do not see this memory.

## What the build checks

| The build stops when | The linker says |
| --- | --- |
| An overlay is over its bytes | the section `.overlay.NAME.itcm` or `.dtcm` is not within its region |
| Two overlays use each other's code or data | `prohibited cross reference` |
| A section names an overlay that `nds.toml` does not have | `a section is for an overlay that nds.toml does not have` |
| `ITCM_CODE` and the SDK need more than what is left | `ITCM_CODE runs into the overlays` |
| `DTCM_DATA` needs more than what is left | `DTCM data overflow` |

It cannot see an address that the program computes or keeps from before a load. Code in main RAM may
call any overlay, and only you know that it is the one in memory.

## What it takes from the rest

- ITCM: what is not reserved holds the interrupt vectors, libnds and your `ITCM_CODE`. Then
  `blood-nds` moves what it can of the SDK there, and with less room it moves less.
- DTCM: about 13,760 bytes are for the overlays, for `DTCM_DATA` and the SDK's own data (2048 bytes, and
  up in steps of 512 when they do not fit), and for the start of the stack. At least 1472 bytes stay with
  the stack.
- The stack keeps its size. Its fast part is smaller by `overlay_dtcm_bytes`, and as much more of
  main RAM takes its place. That comes out of what `malloc` has.
- Main RAM also holds the image of every overlay.

Overlays are for ARM9 games with an `entry`. The linker script comes from the BlocksDS of the kit, and
a version with another layout stops the build instead of guessing. `tests/overlays` runs them on an
emulated DS and DSi.
