// A single foreground producer and consumer per direction. ARM9 owns the
// allocation throughout the ROM. No application pointers cross the link.
#include "config.h"
#include "ipc.h"
#include <string.h>

enum { CHANNEL = FIFO_USER_01, HELLO = 0x701, TRAPPED = 512 };

#ifndef NDS_ARM9_SERVICES
// Counters count bytes, including record padding. Their unsigned difference
// distinguishes full from empty even when both offsets are the same. The
// power-of-two capacity divides 2^32, so the mask also works across overflow.
enum { LINE = 32, HEADER = sizeof(u32), CAPACITY = NDS_IPC_BYTES };
_Static_assert(CAPACITY >= LINE && !(CAPACITY & (CAPACITY - 1)), "invalid IPC capacity");
typedef struct {
    volatile u32 in, out;
    u8 data[CAPACITY] __attribute__((aligned(LINE)));
} Queue;
_Static_assert(sizeof(Queue) == LINE + CAPACITY, "indices must not share a payload cache line");
static Queue *tx, *rx;
#endif

typedef struct __attribute__((aligned(32))) {
    volatile u32 services, result, stop, timer, mic;
    // ARM7 faults have their own result, outside all 256 normal exit codes.
    u32 kind, expr, id;
    char name[61]; // same limit as short_name in tools/llvm/names.blood
#ifndef NDS_ARM9_SERVICES
    Queue to7, to9;
#endif
} Shared;
#ifdef NDS_ARM9_SERVICES
_Static_assert(sizeof(Shared) == 96, "three cache lines for control and trap data");
#else
_Static_assert(sizeof(Shared) == 96 + 2 * (LINE + CAPACITY), "control data and two byte rings");
#endif

static Shared *shared;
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
#ifdef ARM9
    CP15_DrainWriteBuffer(); // Publish control words before the interrupt.
#endif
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
#ifndef NDS_ARM9_SERVICES
static bool closed(void) { return nds_ipc_stopping(); }
#endif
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
#ifndef NDS_ARM9_SERVICES
static bool closed(void) { return nds_ipc_result() != 0 || shared->stop != 0; }
#endif
#endif

#ifdef NDS_ARM9_SERVICES
// No application on ARM9: only the startup, shutdown and fault record exist.
u32 nds_ipc_begin(u32 len) { return 0; }
u32 nds_ipc_commit(void) { return 0; }
s32 nds_ipc_open(void) { return -1; }
void nds_ipc_release(void) {}
static u32 put(const void *data, u32 len) { return 0; }
static u32 get(void *data, u32 len) { return 0; }
#else

static u32 span(u32 len) { return (HEADER + len + LINE - 1) & ~(LINE - 1); }

static u8 *payload(Queue *q) {
#ifdef ARM9
    return memCached(q->data);
#else
    return q->data;
#endif
}

// One record at a time in each direction, private to Shim. The writer fills
// it in any number of parts and nothing is published before commit.
static u32 tx_len, tx_at, rx_len, rx_at;
static bool writing, reading;

// A record starts on a cache line. The header always fits; only the payload
// can wrap. Neither half shares a line with any other live record.
u32 nds_ipc_begin(u32 len) {
    writing = false;
    if (!tx || closed() || len > CAPACITY - HEADER) return 0;
    u32 in = tx->in;
    if (in - tx->out > CAPACITY - span(len)) return 0;
    fence();
    memcpy(payload(tx) + (in & (CAPACITY - 1)), &len, HEADER);
    tx_len = len;
    tx_at = 0;
    return writing = true;
}

static u32 put(const void *data, u32 len) {
    if (!writing || len > tx_len - tx_at) return writing = false;
    u32 pos = (tx->in + HEADER + tx_at) & (CAPACITY - 1), tail = CAPACITY - pos;
    u32 first = len < tail ? len : tail;
    u8 *base = payload(tx);
    if (first) memcpy(base + pos, data, first);
    if (first < len) memcpy(base, (const u8 *)data + first, len - first);
    tx_at += len;
    return 1;
}

u32 nds_ipc_commit(void) {
    if (!writing || tx_at != tx_len) return writing = false;
    writing = false;
    u32 in = tx->in, bytes = span(tx_len);
#ifdef ARM9
    u32 pos = in & (CAPACITY - 1), tail = CAPACITY - pos;
    u8 *base = payload(tx);
    DC_FlushRange(base + pos, bytes < tail ? bytes : tail);
    if (bytes > tail) DC_FlushRange(base, bytes - tail);
    CP15_DrainWriteBuffer();
#endif
    fence();
    tx->in = in + bytes;
    notify();
    return 1;
}

// The next record's length, or -1 if the ring is empty. A zero-byte encoding
// is a real message. Read the length through the uncached alias and validate
// it before Blood allocates memory. Only this CPU advances out, so the record
// stays ours until release.
s32 nds_ipc_open(void) {
#ifdef ARM9
    (void)nds_ipc_result();
#endif
    reading = false;
    if (!rx) return -1;
    u32 out = rx->out, used = rx->in - out;
    if (!used) return -1;
    if (used > CAPACITY || ((out | used) & (LINE - 1))) return -2;
    fence();
    u32 len, pos = out & (CAPACITY - 1);
    memcpy(&len, rx->data + pos, HEADER);
    if (len > CAPACITY - HEADER || span(len) > used) return -2;
#ifdef ARM9
    u32 bytes = span(len), tail = CAPACITY - pos;
    u8 *base = payload(rx);
    DC_InvalidateRange(base + pos, bytes < tail ? bytes : tail);
    if (bytes > tail) DC_InvalidateRange(base, bytes - tail);
#endif
    rx_len = len;
    rx_at = 0;
    reading = true;
    return (s32)len;
}

static u32 get(void *data, u32 len) {
    if (!reading || len > rx_len - rx_at) return 0;
    u32 pos = (rx->out + HEADER + rx_at) & (CAPACITY - 1), tail = CAPACITY - pos;
    u32 first = len < tail ? len : tail;
    u8 *base = payload(rx);
    if (first) memcpy(data, base + pos, first);
    if (first < len) memcpy((u8 *)data + first, base, len - first);
    rx_at += len;
    return 1;
}

// Discard the open record, read or not.
void nds_ipc_release(void) {
    if (!reading) return;
    reading = false;
    fence();
    rx->out = rx->out + span(rx_len);
    // A producer may be waiting for a larger record even if the ring was
    // never full. Each release can be the one that makes its request fit.
    notify();
}
#endif

// Both CPUs are little-endian: numbers in memory are already the bytes to
// send. Blood passes a count of items. Check it before multiplying.
#define ITEMS(bits) \
    u32 nds_ipc_put##bits(const void *data, u32 n) { return n < BIT(28) && put(data, n * (bits / 8)); } \
    u32 nds_ipc_get##bits(void *data, u32 n) { return n < BIT(28) && get(data, n * (bits / 8)); }
ITEMS(8)
ITEMS(16)
ITEMS(32)
