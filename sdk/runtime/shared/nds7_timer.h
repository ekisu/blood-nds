// Native extensions share ARM7 timer 1 with the Blood clock and the
// libnds microphone. Call from foreground code only. Release a successful
// claim on the same CPU after stopping the device, including on errors.
#pragma once
#include <stdbool.h>

#ifdef ARM7
bool nds7_claim_timer(void);
void nds7_release_timer(void);
#else
bool nds7_claim_mic(void);
void nds7_release_mic(void);
#endif
