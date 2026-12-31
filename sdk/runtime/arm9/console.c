// The program of the ROM behind nds.Console.Emulated: it does the calls of a test that runs on the
// computer (sdk/nds/emulated.c), with the same runtime as a game.
#include "runtime.h"
#include "emu.h"

static CallBox room __attribute__((aligned(32)));
#define calls ((CallBox *)memUncached(&room)) // the emulator writes to memory directly
extern u32 nds_pressed(void), nds_touch(void);
extern void emu_calls_at(void *);

static float as_float(u32 word) { union { u32 u; float f; } v = {word}; return v.f; }

int blood_main(int argc, char **argv, char **envp) {
    DC_FlushRange(&room, sizeof(room));
    DC_InvalidateRange(&room, sizeof(room));
    vu32 *go = &calls->go;
    // The computer looks between two frames. Sleeping meanwhile makes the emulator several times faster.
    SetYtrigger(2);
    irqEnable(IRQ_VCOUNT);
    emu_calls_at(&room);
    while (1) {
        while (!*go) cothread_yield_irq(IRQ_VCOUNT);
        const u32 *next = calls->queue, *end = next + calls->words;
        while (next < end) switch (*next++) {
#include "calls.inc" // generated from nds.Shim by tools/build/calls.blood
        default: stop("this ROM and the nds package differ", "");
        }
        calls->pressed = nds_pressed();
        calls->touch = nds_touch();
        *go = 0;
    }
}