// What a game built for `blood-nds emu` and libexec/emu.c say to each other, through main memory.
#pragma once
#include <stdint.h>

#define EMU_MAGIC {0x6E64732D, 0x656D752D, 0x626F782D, 0xB100D001}
enum { EMU_PIXEL = 1, EMU_HOLD, EMU_SHOT };
enum { EMU_RUNNING, EMU_ENDED, EMU_CRASHED };

typedef struct {
    uint32_t magic[4];
    uint32_t test;       // which test to run, written before the console starts
    uint32_t ask, a, b, c, answer; // ask goes back to 0 once it is done
    uint32_t state, code; // how the program ended
    uint32_t frames;     // shown by the game so far
} EmuBox;