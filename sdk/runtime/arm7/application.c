// SPDX-License-Identifier: Zlib
// SPDX-FileNotice: Modified from the BlocksDS default ARM7 program.
//
// Copyright (C) 2005 Michael Noland (joat)
// Copyright (C) 2005 Jason Rogers (Dovoto)
// Copyright (C) 2005-2015 Dave Murphy (WinterMute)
// Copyright (C) 2023 Antonio Niño Díaz

// Startup for an opt-in Blood application, based on the BlocksDS default
// core in arm7.c. The prelinked core remains the default for ARM9 games.
#include <nds.h>
#include <stdlib.h>
#include <dswifi7.h>
#include <maxmod7.h>

#include "config.h"
#include "ipc.h"

extern int blood_main(int argc, char **argv, char **envp);
extern u8 nds_stack_end[];
extern void *fake_heap_end;

static volatile bool power;
static bool ready;
static u32 services;
static void button(void) { power = true; }
static bool leaving(void) {
    const u16 mask = KEY_SELECT | KEY_START | KEY_L | KEY_R;
    return power || !(REG_KEYINPUT & mask);
}

// Initialization is idempotent. Once ready, the ARM9 sees a fixed set of
// services. Keep power, storage and the clock even for a custom application.
static bool install(u32 bit) {
    if (ready || (services & bit)) return false;
    services |= bit;
    return true;
}
void nds7_system_init(void) {
    if (!install(NDS7_SYSTEM)) return;
    setPowerButtonCB(button);
    initClockIRQSystemTask();
}
void nds7_input_init(void) {
    if (!install(NDS7_INPUT)) return;
    touchInit();
    irqSet(IRQ_VBLANK, inputGetAndSend);
    irqEnable(IRQ_VBLANK);
}
void nds7_wifi_init(void) {
    if (install(NDS7_WIFI)) installWifiFIFO();
}
void nds7_sound_init(void) {
    if (install(NDS7_SOUND)) installSoundFIFO();
}
void nds7_music_init(void) {
    if (install(NDS7_MUSIC)) mmInstall(FIFO_MAXMOD);
}
void nds7_camera_init(void) {
    if (isDSiMode() && install(NDS7_CAMERA)) installCameraFIFO();
}
void nds7_ready(void) {
    if (ready) return;
    nds7_system_init();
    ready = true;
    nds_ipc_ready(services);
}
u32 nds7_running(void) { return !leaving() && !nds_ipc_stopping(); }
void nds7_frame(void) { cothread_yield_irq(IRQ_VBLANK); }
u32 nds7_keys(void) { return ~REG_KEYINPUT & 0x3ff; }
u32 nds7_ticks(void) { return systemCounterGetTicks(); }

// Only the counter runs in the IRQ. The Blood caller owns the cadence and
// can tell from the difference between counts if it missed a deadline.
static volatile u32 ticks;
static bool ticking;
static void tick(void) { ticks++; }
u32 nds7_timer_start(u32 hz) {
    if (ticking || hz < 8 || hz > 1000 || !nds7_claim_timer()) return 0;
    ticking = true;
    ticks = 0;
    timerStart(1, ClockDivider_64, TIMER_FREQ_64((int)hz), tick);
    return 1;
}
u32 nds7_timer_next(u32 previous) {
    while (ticking && ticks == previous && nds7_running())
        cothread_yield_irq(IRQ_TIMER1 | IRQ_VBLANK);
    return ticks;
}
void nds7_timer_stop(void) {
    if (!ticking) return;
    timerStop(1);
    ticking = false;
    nds7_release_timer();
}

#ifdef NDS_ARM7_HEAP
extern u8 __heap_base[];
u32 nds_mem_pages(void) { return ((u32)__heap_base >> 16) + 1; }
#endif

// Returning from ARM7 main resets the console, even if ARM9 is still
// drawing or writing to the card. Keep servicing IRQs and FIFO until exit.
static void complete(u32 code) {
    nds7_timer_stop();
    nds_ipc_finish(code);
    while (!leaving()) nds7_frame();
}

// Keep servicing interrupts even after a trap. The ARM9 may still need the
// filesystem, including for its crash log.
_Noreturn void nds_trap(const Trap *reason) {
    nds7_timer_stop();
    nds_ipc_trap(reason);
    while (!leaving()) nds7_frame();
    exit(1);
}
__attribute__((used)) static const Trap stack_error = { .kind = NDS7_STACK_OVERFLOW };
__attribute__((naked, noreturn, target("arm"))) void nds_too_deep(void) {
    __asm__("ldr sp, =__sp_usr\n ldr r0, =stack_error\n b nds_trap");
}

int main(void) {
    // DS libc otherwise grows its heap into the main and IRQ stacks. In
    // DSi mode libc uses a different bank (TWL IWRAM).
    if (!isDSiMode()) fake_heap_end = nds_stack_end;
    enableSound();
    readUserSettings();
    ledBlink(0);
    irqInit();
    fifoInit();
    systemCounterSetup();
    installSystemFIFO();
    irqEnable(IRQ_VBLANK);
    if (!nds_ipc_attach()) return 1;
#ifndef NDS_ARM7_CUSTOM
    nds7_system_init();
    nds7_wifi_init();
    nds7_sound_init();
    nds7_camera_init();
    nds7_music_init();
    nds7_input_init();
    nds7_ready();
#endif
    int code = blood_main(0, NULL, NULL);
    complete(ready ? code : 254);
    return 0;
}
