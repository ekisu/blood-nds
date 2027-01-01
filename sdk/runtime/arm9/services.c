// No ARM9 application. libnds sets up the CPUs, system FIFO and interrupt
// dispatch. There is no game frame, rendering, audio setup or Blood heap.
#include "runtime.h"

#ifdef NDS_EMU
#include "emu.h"
static EmuBox emu __attribute__((aligned(32), used)) = {.magic = EMU_MAGIC};
#endif
#ifdef NDS_LAB
#include <fat.h>
#include "unlaunch.h"
static void timeout(void) {
    static u32 frames;
    if (++frames > NDS_LAB_SECONDS * 60) unlaunch_boot("sdmc:/lab/lab.nds");
}
#endif

// The minimal ARM9 has no game console or renderer. Bring up a text screen
// only for an ARM7 fault. Report it through the usual emulator and Lab paths.
_Noreturn void stop(const char *why, const char *where) {
    nds_ipc_stop();
    consoleDemoInit();
    consolePrintString("\n BLOOD STOPPED\n\n ");
    consolePrintString(why);
    consolePrintString("\n\n ");
    consolePrintString(where);
#ifdef NDS_EMU
    static char line[144]; // melonDS reads main memory, not the DTCM stack.
    snprintf(line, sizeof(line), "nds> crash: %s %s\n", why, where);
    for (char *p = line; *p; p++) if (*p == '%') *p = 1;
    nocashMessage(line);
    volatile EmuBox *box = memUncached(&emu);
    box->code = 1;
    box->state = EMU_CRASHED;
#endif
#ifdef NDS_LAB
    if (fatInitDefault()) {
        FILE *log = fopen(LAB_LOG, "ab");
        if (log) { fprintf(log, "crash: %s %s\n", why, where); fclose(log); }
    }
    unlaunch_boot("sdmc:/lab/lab.nds");
#endif
    for (;;) swiWaitForVBlank();
}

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
        FILE *log = fopen(LAB_LOG, "ab");
        if (log) { fprintf(log, "end: %d\n", code); fclose(log); }
    }
    unlaunch_boot("sdmc:/lab/lab.nds");
#endif
#ifdef NDS_EMU
    for (;;) nds_ipc_wait();
#endif
    return code;
}
