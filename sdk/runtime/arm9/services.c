// No ARM9 application. libnds sets up the CPUs, system FIFO and interrupt
// dispatch. There is no game frame, rendering, audio setup or Blood heap.
#include <nds.h>
#include "config.h"
#include "ipc.h"

#ifdef NDS_EMU
#include "emu.h"
static EmuBox emu __attribute__((aligned(32), used)) = {.magic = EMU_MAGIC};
#endif
#ifdef NDS_LAB
#include <fat.h>
#include <stdio.h>
#include "unlaunch.h"
static void timeout(void) {
    static u32 frames;
    if (++frames > NDS_LAB_SECONDS * 60) unlaunch_boot("sdmc:/lab/lab.nds");
}
#endif

int main(void) {
#ifdef NDS_LAB
    irqSet(IRQ_VBLANK, timeout);
#endif
    bool attached = nds_ipc_attach();
    if (attached) {
        while (!nds_ipc_result()) nds_ipc_wait();
    }
    int code = attached ? (nds_ipc_result() & 255) : 254;
#ifdef NDS_EMU
    volatile EmuBox *box = memUncached(&emu);
    nocashMessage("nds> ARM7 ended\n");
    box->code = code;
    box->state = attached ? EMU_ENDED : EMU_CRASHED;
#endif
#ifdef NDS_LAB
    if (attached && fatInitDefault()) {
        FILE *log = fopen("sd:/lab/out.log", "ab");
        if (log) { fprintf(log, "end: %d\n", code); fclose(log); }
    }
    unlaunch_boot("sdmc:/lab/lab.nds");
#endif
#ifdef NDS_EMU
    for (;;) nds_ipc_wait();
#endif
    return code;
}
