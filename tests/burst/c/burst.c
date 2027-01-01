#include <nds.h>
#include <malloc.h>

u32 burst_in_use(void) { return mallinfo().uordblks; }
void burst_rest(u32 frames) { while (frames--) cothread_yield_irq(IRQ_VBLANK); }
