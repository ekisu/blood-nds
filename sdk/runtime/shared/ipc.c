// A single foreground producer and consumer per direction. ARM9 owns the
// allocation throughout the ROM. No application pointers cross the link.
#include "config.h"
#include "ipc.h"
#include <string.h>

enum { CHANNEL = FIFO_USER_01, HELLO = 0x701, TRAPPED = 512, WORDS = 16, BLOCKS = 4, BYTES = 320 };
typedef struct __attribute__((aligned(32))) {
    u8 data[BYTES];
} Block;
typedef struct {
    volatile u32 word_in, word_out, block_in, block_out;
    volatile u32 words[WORDS], lengths[BLOCKS];
    Block blocks[BLOCKS];
} Queue;
typedef struct __attribute__((aligned(32))) {
    volatile u32 services, result, stop, timer, mic;
    // ARM7 faults have their own result, outside all 256 normal exit codes.
    u32 kind, expr, id;
    char name[61]; // same limit as short_name in tools/llvm/names.blood
#ifndef NDS_ARM9_SERVICES
    Queue to7, to9;
#endif
} Shared;
_Static_assert(sizeof(Block) == BYTES && _Alignof(Shared) == 32, "whole cache lines");

#ifdef NDS_ARM9_SERVICES
_Static_assert(sizeof(Shared) == 96, "three cache lines for control and trap data");
#else
_Static_assert(sizeof(Shared) == 2848, "control data and two queues");
#endif

static Shared *shared;
static Queue *tx, *rx;
static inline void fence(void) { __asm__ volatile("" ::: "memory"); }

#ifdef ARM9
#include <nds/arm9/cp15.h>
#include "runtime.h"
#include "arm7/gen/functions.h"
#include "trap.h"
static Shared storage;
#ifdef NDS_ARM7_HEAP
// Blood reports the end of its address space in whole wasm pages. The
// ARM7 link takes the address from this ELF, after the optional ITCM pass.
u8 nds7_heap[65536] __attribute__((aligned(65536)));
#endif
#endif

// A notification is a hint. VBlank also wakes waiters if a FIFO is full
// or the interrupt arrived just before a yield. Never wait in a handler.
static void bell(u32 value, void *unused) { (void)value; (void)unused; }
static void notify(void) {
    fence();
    fifoSendValue32(CHANNEL, 1);
}
void nds_ipc_wait(void) {
    cothread_yield_irq(IRQ_RECV_FIFO | IRQ_VBLANK);
#ifdef ARM9
    (void)nds_ipc_result();
#endif
}
static bool expired(u32 start) {
    return (u32)systemCounterGetTicks() - start >= 5 * (BUS_CLOCK / 64);
}

bool nds_ipc_attach(void) {
    u32 start = systemCounterGetTicks();
#ifdef ARM7
    fifoSetValue32Handler(CHANNEL, bell, NULL);
    while (!fifoSendValue32(CHANNEL, HELLO)) {
        if (expired(start)) return false;
        nds_ipc_wait();
    }
    while (!fifoCheckAddress(CHANNEL)) {
        if (expired(start)) return false;
        nds_ipc_wait();
    }
    shared = fifoGetAddress(CHANNEL);
#ifndef NDS_ARM9_SERVICES
    tx = &shared->to9;
    rx = &shared->to7;
#endif
#else
    // Publish zeroed BSS before handing exclusive payload lines to ARM7.
    DC_FlushRange(&storage, sizeof(storage));
#ifdef NDS_ARM7_HEAP
    DC_FlushRange(nds7_heap, sizeof(nds7_heap));
#endif
    shared = memUncached(&storage);
#ifndef NDS_ARM9_SERVICES
    tx = &shared->to7;
    rx = &shared->to9;
#endif
    while (!fifoCheckValue32(CHANNEL)) {
        if (expired(start)) return false;
        nds_ipc_wait();
    }
    if (fifoGetValue32(CHANNEL) != HELLO) return false;
    fifoSetValue32Handler(CHANNEL, bell, NULL);
    while (!fifoSendAddress(CHANNEL, &storage)) {
        if (expired(start)) return false;
        nds_ipc_wait();
    }
    while (!shared->services && !shared->result) {
        if (expired(start)) return false;
        nds_ipc_wait();
    }
    (void)nds_ipc_result(); // A custom entry may trap before ready.
    // A fast entry may have called ready AND returned between the reads.
    if (!shared->services) return false;
#endif
    return true;
}

#ifdef ARM7
// A function is either a numeric ID (resolved on ARM9) or a name in
// ARM7-private RAM. Copy the latter while it is still valid. Never send a
// pointer. The result word commits the entire record before the wakeup.
void nds_ipc_trap(const Trap *t) {
    if (t) {
        shared->kind = t->kind;
        shared->expr = t->expr;
        if (t->len) {
            u32 n = t->len < sizeof(shared->name) ? t->len : sizeof(shared->name) - 1;
            memcpy(shared->name, t->fn, n);
            shared->name[n] = 0;
        } else {
            shared->id = (u32)t->fn;
        }
    }
    fence();
    shared->result = TRAPPED;
    notify();
}
#else
// Keep the ARM7 name table and formatting off the ARM7 stack and out of
// its limited IWRAM. Called from the foreground, never the FIFO handler.
static _Noreturn void arm7_failed(void) {
    fence();
    u32 kind = shared->kind;
    if (kind == NDS7_STACK_OVERFLOW) stop("ARM7: stack overflow", "");
    const char *reason = kind < sizeof(trap_names) / sizeof(trap_names[0]) ? trap_names[kind] : "stopped";
    char why[48], where[96] = "";
    snprintf(why, sizeof(why), "ARM7: %s", reason);
    if (kind) {
        const char *fn = shared->name[0] ? shared->name : function_name(shared->id);
        snprintf(where, sizeof(where), "in %s (expr %ld)", fn, (long)(s32)shared->expr);
    }
    stop(why, where);
}
#endif

u32 nds_ipc_result(void) {
    u32 result = shared ? shared->result : 0;
#ifdef ARM9
    if (result == TRAPPED) arm7_failed();
#endif
    return result;
}

#ifdef ARM7
// One writer per flag. Announce before checking the other CPU. On a
// simultaneous start both callers can fail, but they cannot both succeed.
bool nds7_claim_timer(void) {
    if (shared->timer) return false;
    shared->timer = 1;
    if (!shared->mic && !(TIMER_CR(1) & TIMER_ENABLE)) return true;
    shared->timer = 0;
    return false;
}
void nds7_release_timer(void) { shared->timer = 0; }
bool nds_ipc_stopping(void) { return shared->stop != 0; }
void nds_ipc_ready(u32 services) {
    fence();
    shared->services = services;
    notify();
}
void nds_ipc_finish(u32 code) {
    fence();
    shared->result = 256 + (code & 255);
    notify();
}
static bool closed(void) { return nds_ipc_stopping(); }
#else
bool nds7_has(u32 services) { return shared && (shared->services & services) == services; }
bool nds7_claim_mic(void) {
    if (!nds7_has(NDS7_SOUND) || shared->mic) return false;
    shared->mic = 1;
    CP15_DrainWriteBuffer();
    if (!shared->timer) return true;
    shared->mic = 0;
    return false;
}
void nds7_release_mic(void) { shared->mic = 0; }
void nds_ipc_stop(void) {
    if (!shared || shared->stop) return; // An ARM9 fault can precede attach.
    shared->stop = 1;
    notify();
}
static bool closed(void) { return nds_ipc_result() != 0 || shared->stop != 0; }
#endif

u32 nds_ipc_send(u32 value) {
    if (!tx || closed()) return 0;
    u32 i = tx->word_in;
    if (i - tx->word_out >= WORDS) return 0;
    tx->words[i % WORDS] = value;
    fence();
    tx->word_in = i + 1;
    notify();
    return 1;
}

// A producer may fill the last slot while we copy. Publish the consumed
// index first, then sample the producer's index. If it has already refilled
// this slot, the producer has seen the space and needs no wakeup.
static void release_slot(volatile u32 *out, const volatile u32 *in, u32 old, u32 capacity) {
    fence();
    *out = old + 1;
    if (*in - old == capacity) notify();
}
u32 nds_ipc_pending(void) {
#ifdef ARM9
    (void)nds_ipc_result();
#endif
    return rx && rx->word_in != rx->word_out;
}
u32 nds_ipc_take(void) {
    if (!rx) return 0;
    u32 i = rx->word_out;
    if (i == rx->word_in) return 0;
    u32 value = rx->words[i % WORDS];
    release_slot(&rx->word_out, &rx->word_in, i, WORDS);
    return value;
}

u32 nds_ipc_write(const u8 *data, u32 len) {
    if (!tx || closed() || !len || len > BYTES) return 0;
    u32 i = tx->block_in;
    if (i - tx->block_out >= BLOCKS) return 0;
    Block *slot = &tx->blocks[i % BLOCKS];
#ifdef ARM9
    slot = memCached(slot);
#endif
    memcpy(slot->data, data, len);
#ifdef ARM9
    DC_FlushRange(slot, sizeof(*slot));
#endif
    tx->lengths[i % BLOCKS] = len;
    fence();
    tx->block_in = i + 1;
    notify();
    return 1;
}

u32 nds_ipc_size(void) {
#ifdef ARM9
    (void)nds_ipc_result();
#endif
    if (!rx) return 0;
    u32 i = rx->block_out;
    return i == rx->block_in ? 0 : rx->lengths[i % BLOCKS];
}
u32 nds_ipc_read(u8 *data, u32 room) {
    u32 len = nds_ipc_size();
    if (!len || len > room || len > BYTES) return 0;
    u32 i = rx->block_out;
    Block *slot = &rx->blocks[i % BLOCKS];
#ifdef ARM9
    slot = memCached(slot);
    DC_InvalidateRange(slot, sizeof(*slot));
#endif
    memcpy(data, slot->data, len);
    release_slot(&rx->block_out, &rx->block_in, i, BLOCKS);
    return len;
}
