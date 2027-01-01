// Private interface between the two startup files and the shared transport.
// No IPCSYNC bits are reserved. FIFO_USER_01 belongs to opt-in builds only.
#pragma once
#include <nds.h>
#include "nds7_timer.h"

enum {
    NDS7_SYSTEM = BIT(0), NDS7_INPUT = BIT(1), NDS7_WIFI = BIT(2),
    NDS7_SOUND = BIT(3), NDS7_MUSIC = BIT(4), NDS7_CAMERA = BIT(5)
};

bool nds_ipc_attach(void);
// Zero while running, 256 + exit code on return. ARM9 reports a trap instead of returning it.
u32 nds_ipc_result(void);
void nds_ipc_wait(void);
enum { NDS7_STACK_OVERFLOW = 0xffffffffu };
#ifdef ARM7
#include "trap.h"
void nds_ipc_trap(const Trap *reason);
void nds_ipc_ready(u32 services);
void nds_ipc_finish(u32 code);
bool nds_ipc_stopping(void);
#else
bool nds7_has(u32 services);
void nds_ipc_stop(void);
#endif
