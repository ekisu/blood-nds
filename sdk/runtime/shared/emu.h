// What a ROM built for the emulator and sdk/nds/emulator.h say to each other, through main memory.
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
    uint32_t calls;      // where a console ROM has its CallBox, once it is ready
} EmuBox;

// The calls of a test on the computer (sdk/nds/emulated.c), for a console ROM (console.c) to do.
#define CALL_WORDS 65536
typedef struct {
    uint32_t go, words;   // go is back to 0 when all of them are done
    uint64_t answer;      // of the last one
    uint32_t pressed, touch;
    uint32_t queue[CALL_WORDS], out[CALL_WORDS]; // calls with what they take, and a list they fill
} CallBox;