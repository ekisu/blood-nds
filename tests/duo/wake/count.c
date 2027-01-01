// ARM9 observes the actual transport IRQs. FIFO_USER_02 is a one-way test
// barrier, so neither the barrier nor a VBlank can count as a wakeup.
#include <nds.h>
#ifdef ARM9
static volatile u32 count;
static void arrived(u32 value, void *arg) {
    if (value == 1) ++count;
}
void listen_for_space(void) { fifoSetValue32Handler(FIFO_USER_01, arrived, NULL); }
u32 notifications(void) { return count; }
u32 release_one(void) { return fifoSendValue32(FIFO_USER_02, 1); }
#else
u32 may_receive(void) {
    return fifoCheckValue32(FIFO_USER_02) && fifoGetValue32(FIFO_USER_02) == 1;
}
#endif
