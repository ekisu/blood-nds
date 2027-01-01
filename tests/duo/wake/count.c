// Count outgoing transport notifications, so VBlank alone cannot pass the test.
#include <nds.h>

static u32 bells;
u32 notifications(void) { return bells; }

bool __real_fifoSendValue32(u32 channel, u32 value);
bool __wrap_fifoSendValue32(u32 channel, u32 value) {
    bool sent = __real_fifoSendValue32(channel, value);
    if (sent && channel == FIFO_USER_01) bells++;
    return sent;
}
