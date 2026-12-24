// Restart the DSi into a ROM on its SD card. Unlaunch, the boot code most unlocked DSi have,
// looks for this request at 0x02000800 when the console restarts.
#pragma once
#include <nds.h>

// The request lands on top of this program's own code, so from the first write on everything must
// run from ITCM, use the stack (DTCM) and call nothing.
__attribute__((noinline, optimize("no-tree-loop-distribute-patterns")))
ITCM_CODE static void unlaunch_write_and_reset(const u8 *request) {
    vu8 *ram = (vu8 *)0x02000800;
    for (int i = 0; i < 0x400; i++) ram[i] = request[i];
    // Clean the whole data cache, line by line, then wait for the writes.
    for (u32 way = 0; way < 4; way++)
        for (u32 line = 0; line < 0x400; line += 32)
            asm volatile("mcr p15, 0, %0, c7, c14, 2" ::"r"(way << 30 | line));
    asm volatile("mcr p15, 0, %0, c7, c10, 4" ::"r"(0));
    while (REG_IPC_FIFO_CR & IPC_FIFO_SEND_FULL) {}
    REG_IPC_FIFO_TX = (u32)FIFO_PM << 28 | 1 << 26 | PM_REQ_REBOOT; // as fifoSendValue32 packs it
    while (1) {}
}

// path is like "sdmc:/lab/lab.nds". Returns only when this is not a DSi.
__attribute__((unused)) static void unlaunch_boot(const char *path) {
    if (!isDSiMode()) return;
    u8 request[0x400] = "AutoLoadInfo"; // on the stack, which is in DTCM
    u16 *half = (u16 *)request;
    half[0x0C / 2] = 0x3F0;  // length the checksum covers
    half[0x10 / 2] = 1 | 2;  // use the path and the colors below
    half[0x14 / 2] = half[0x16 / 2] = 0;
    for (int i = 0; path[i] && i < 0x103; i++) half[0x38 / 2 + i] = path[i];
    half[0x0E / 2] = swiCRC16(0xFFFF, request + 0x10, 0x3F0);
    enterCriticalSection();
    unlaunch_write_and_reset(request);
}
