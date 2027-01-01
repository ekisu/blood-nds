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
u32 nds_ipc_result(void); // zero while running, 256 + exit code after publication
void nds_ipc_wait(void);
#ifdef ARM7
void nds_ipc_ready(u32 services);
void nds_ipc_finish(u32 code);
bool nds_ipc_stopping(void);
#else
bool nds7_has(u32 services);
void nds_ipc_stop(void);
#endif
