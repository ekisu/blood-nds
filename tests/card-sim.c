// card-sim: a made-up Wi-Fi card for tests/card. It answers the commands of DSWifi's own code while it starts.
// With -DBUS, a made-up controller instead, for the code that sends one command.
#include <nds.h>
#include <stdlib.h>
#include "arm7/twl/sdio.h"

u32 sim_registers[256];
u32 REG_SCFG_WL, REG_IME;

#ifdef BUS
bool wifi_ndma_wait(void) { return true; }
void wifi_ndma_read(void *a, u32 b) {}
void wifi_ndma_write(const void *a, u32 b) {}

int main(int argc, char **argv) {
    static u32 words[1 << 20];
    wifi_sdio_ctx ctx = {.block_size = 4};
    wifi_sdio_command cmd = {.cmd = 52, .response_type = wifi_sdio_resp_48bit};
    if (!strcmp(argv[1], "busy")) sim_registers[WIFI_SDIO_OFFS_IRQ_STAT1 / 4] = WIFI_SDIO_STAT1_CMD_BUSY << 16;
    if (!strcmp(argv[1], "endless")) { // it always has another word, and never the end
        sim_registers[WIFI_SDIO_OFFS_IRQ32 / 4] = 0x100;
        cmd.data_transfer = true;
        cmd.data_direction = wifi_sdio_data_read;
        ctx.buffer = words;
        ctx.size = sizeof(words);
    }
    wifi_sdio_send_command(&ctx, cmd, 0);
    bool good = ctx.status & 4;
    printf("%s the bus: %s: the command ends with an error\n", good ? "ok    " : "FAILED", argv[1]);
    return !good;
}

#else
#include <setjmp.h>
#include <dswifi_common.h>
#include "arm7/twl/card.h"
#include "arm7/twl/ath/bmi.h"
#include "arm7/twl/ath/mbox.h"
#include "arm7/twl/ath/wmi.h"
#include "common/wifi_shared.h"

// ---- What DSWifi asks of the rest ----

static Wifi_MainStruct shared;
volatile Wifi_MainStruct *WifiData = &shared;
static bool ready;
static int good_packets, wrong_packets;

void Wifi_RandomAddEntropy(u32 x) {}
void Wifi_NTR_GetWfcSettings(void) {}
void Wifi_TWL_GetWfcSettings(bool x) {}
int Wifi_GetWfcAccessPointIndex(const void *a, size_t b) { return -1; }
void Wifi_AccessPointClearAll(void) {}
void Wifi_TWL_TxArm9QueueFlush(void) {}
u8 *Wifi_TWL_RxReserve(size_t n) { return NULL; }
void Wifi_TWL_RxCommit(u8 *a, size_t n) {}
void wifi_ndma_init(void) {}
bool wifi_ndma_wait(void) { return true; }
void wpa_mbedtls_init(void) {}
void data_handle_auth(u8 *a, u32 b, const u8 *c, const u8 *d) {}
u16 wmi_idk;
void wmi_init(void) { ready = false; }
bool wmi_is_ready(void) { return ready; }
bool wmi_is_ap_connected(void) { return false; }
bool wmi_is_ap_connecting(void) { return false; }
void wmi_scan_mode_start(void) {}
void wmi_scan_mode_tick(void) {}
void wmi_connect(void) {}
void wmi_disconnect_cmd(void) {}
int wifi_sdio_waits __attribute__((weak)) = -1; // so that the code before it can be tried too
void Wifi_TWL_Update(void);

enum { HELLO = 0x21, READY = 0x1003, HELLO_SIZE = 20, READY_SIZE = 200 };
void htc_handle_pkt(u16 cmd, u8 *data, u32 len, u32 ack) { if (cmd == HELLO && len == HELLO_SIZE) good_packets++; else wrong_packets++; }
void wmi_handle_pkt(u16 cmd, u8 *data, u32 len, u32 ack) { if (cmd == READY && len == READY_SIZE) { good_packets++; ready = true; } else wrong_packets++; }

// ---- The card ----

typedef enum {
    WELL,
    NO_ANSWER,   // no command gets an answer
    NO_VOLTAGE,  // it never says that it can work
    NO_FUNCTION, // nor that the Wi-Fi is on
    NO_REGISTER, // its first program stops answering
    BAD_LENGTH,  // of its version
    NO_FIRMWARE, // the other program never starts
    LOST,        // it starts, but its first interrupt is lost
    HALF,        // it starts, says hello and no more
    FLOOD,       // once ready, there is always one more packet
} Fault;
static Fault fault;
static int faulty;    // how many starts go wrong
static int starts, commands, slow, most_slow;
static bool enabled, running;
static u8 in[16], out[32], data[4], read_at[4], write_at[4];
static int in_size, out_size, out_at;
static u32 word;
static u8 packets[2][0x200];
static int packet, packet_end;
static void (*handler)(void);
static bool interrupts, told;
static jmp_buf hangs;

static bool wrong(Fault f) { return fault == f && starts <= faulty; }
static u32 get32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static void reply(u32 v) { memcpy(out + out_size, &v, 4); out_size += 4; }

static void make_packet(u8 *p, u8 type, u16 cmd, u16 size, const u8 *next) {
    u16 len = 2 + size + (next ? 8 : 0);
    memset(p, 0, 0x200);
    p[0] = type; p[1] = next ? 2 : 0; memcpy(p + 2, &len, 2); p[4] = next ? 8 : 0;
    memcpy(p + 6, &cmd, 2);
    if (next) { // how the next one begins
        u8 *ack = p + 8 + size;
        ack[0] = 2; ack[1] = 6; ack[2] = 0xAA; memcpy(ack + 3, next, 4); ack[7] = 0x55;
    }
}
static void firmware(void) {
    running = true;
    make_packet(packets[1], MBOXPKT_WMI, READY, READY_SIZE, NULL);
    make_packet(packets[0], MBOXPKT_HTC, HELLO, HELLO_SIZE, packets[1]);
    packet = 0;
    packet_end = wrong(HALF) ? 1 : 2;
    told = false;
}
static bool pending(void) { return running && packet < packet_end; }

// What its first program is asked, a word at a time
static void bootloader(bool last) {
    u32 ask = get32(in);
    if (!last) return;
    in_size = out_size = out_at = 0;
    if (ask == BMI_GET_TARGET_ID) {
        reply(0xFFFFFFFF);
        reply(wrong(BAD_LENGTH) ? 4 : 12);
        reply(0x20000188);
        reply(2);
    }
    if (ask == BMI_READ_SOC_REGISTER && !wrong(NO_REGISTER)) reply(0);
    if (ask == BMI_DONE && !wrong(NO_FIRMWARE)) firmware();
}
static u8 func1_read(u32 at) {
    if (at == 0xFF) return out_at < out_size ? out[out_at++] : 0;
    if (at == F1_RX_LOOKAHEAD_VALID) return out_at < out_size;
    if (at == F1_HOST_INT_STATUS) return pending();
    if (at >= F1_RX_LOOKAHEAD0 && at < F1_RX_LOOKAHEAD0 + 4) return pending() ? packets[packet][at - F1_RX_LOOKAHEAD0] : 0;
    if (at >= 0x474 && at < 0x478) return word >> (at - 0x474) * 8;
    return 0;
}
static void func1_write(u32 at, u8 v) {
    if (at == 0 || at == 0xFF) { if (in_size < 16) in[in_size++] = v; bootloader(at == 0xFF); }
    if (at >= 0x474 && at < 0x478) data[at - 0x474] = v;
    if (at >= 0x478 && at < 0x47C) write_at[at - 0x478] = v;
    if (at >= 0x47C && at < 0x480) read_at[at - 0x47C] = v;
    if (at == 0x47C) word = get32(read_at) == 0x520058 ? running : 0; // the lowest byte comes last
    if (at == 0x478 && get32(write_at) == 0x4000) { running = false; in_size = out_size = out_at = 0; } // it starts again
}
static void begins(void) {
    starts++;
    enabled = running = false;
    slow = 0;
}
void wifi_sdio_controller_init(void) { begins(); }
void wifi_sdio_send_command(wifi_sdio_ctx *ctx, wifi_sdio_command cmd, u32 args) {
    ctx->status = 1;
    ctx->resp[0] = 0;
    if (++commands > 3000000) longjmp(hangs, 1); // in one frame
    if (wifi_sdio_waits == 0) { ctx->status = 4; return; }
    if (wrong(NO_ANSWER)) {
        if (wifi_sdio_waits > 0) wifi_sdio_waits--;
        if (++slow > most_slow) most_slow = slow;
        ctx->status = 4;
        return;
    }
    u32 at = args >> 9 & 0x1FFFF;
    bool write = args >> 31, one = args >> 28 & 7;
    switch (cmd.cmd) {
    case 5: ctx->resp[0] = 0xFF8000 | (args && !wrong(NO_VOLTAGE) ? 0x80000000 : 0); break;
    case 52:
        if (one && write) func1_write(at, args);
        else if (one) ctx->resp[0] = func1_read(at);
        else if (write && at == 2) enabled = args & 2;
        else if (at == 3) ctx->resp[0] = enabled && !wrong(NO_FUNCTION) ? 2 : 0;
        break;
    case 53:
        if (!write && pending() && ctx->size >= 0x80) {
            memcpy(ctx->buffer, packets[packet], ctx->size < 0x200 ? ctx->size : 0x200);
            if (!(packet == 1 && wrong(FLOOD))) packet++;
        }
        break;
    }
}
void wifi_sdio_switch_device(wifi_sdio_ctx *ctx) {}
void wifi_sdio_setclk(u32 x) {}
void wifi_sdio_stop(void) {}
void wifi_sdio_enable_cardirq(bool on) {}
u16 wifi_sdio_get_cardirq_stat(void) { return 0; }
void irqSetAUX(u32 mask, void (*f)(void)) { handler = f; }
void irqEnableAUX(u32 mask) { interrupts = true; }
void irqDisableAUX(u32 mask) { interrupts = false; }

// ---- The scenes ----

static int frames;
static void frame(void) {
    commands = 0;
    Wifi_TWL_Update();
    commands = 0;
    // One interrupt when there is something to say, not one for each packet
    if (interrupts && pending() && !told) { told = true; if (!wrong(LOST)) handler(); }
    frames++;
}
static int failed;
static void check(const char *name, bool good, const char *more) {
    printf("%s %s%s\n", good ? "ok    " : "FAILED", name, more);
    failed += !good;
}
static void begin(Fault what, int times) {
    static u32 zero;
    memset(&shared, 0, sizeof(shared));
    shared.flags7 = WFLAG_ARM7_ACTIVE;
    shared.reqFlags = WFLAG_REQ_DSI_MODE;
    wifi_card_deinit();
    fault = what;
    faulty = times;
    starts = frames = good_packets = wrong_packets = most_slow = 0;
    ready = false;
    shared.reqMode = WIFIMODE_NORMAL;
}
// It starts again until it is ready, in at most SECONDS. A start that goes wrong has at most 3 long waits.
static void scene(const char *name, Fault what, int times, int want_starts, int seconds) {
    char more[120] = ": the ARM7 does not come back";
    volatile bool good = false;
    begin(what, times);
    if (!setjmp(hangs)) {
        while (shared.curMode != WIFIMODE_NORMAL && frames < 60 * 60) frame();
        good = shared.curMode == WIFIMODE_NORMAL && starts == want_starts && frames <= seconds * 60 && !wrong_packets && most_slow <= 3;
        snprintf(more, sizeof(more), ": %s after %.1f s and %d starts, %d packets misread, %d long waits at most",
                 shared.curMode == WIFIMODE_NORMAL ? "ready" : "NOT ready", frames / 60.0, starts, wrong_packets, most_slow);
    }
    check(name, good, more);
}

int main(void) {
    scene("a card that starts", WELL, 0, 1, 1);
    scene("it does not answer, once", NO_ANSWER, 1, 2, 1);
    scene("it does not answer, 4 times", NO_ANSWER, 4, 5, 8);
    scene("it never agrees on the voltage", NO_VOLTAGE, 1, 2, 1);
    scene("its Wi-Fi does not turn on", NO_FUNCTION, 1, 2, 1);
    scene("its first program stops answering", NO_REGISTER, 1, 2, 1);
    scene("the length of its version is wrong", BAD_LENGTH, 1, 2, 1);
    scene("its firmware does not start", NO_FIRMWARE, 1, 2, 1);
    scene("its first interrupt is lost", LOST, 1, 1, 3);
    scene("it says hello and then nothing", HALF, 1, 2, 11);

    char more[80] = ": the ARM7 does not come back";
    volatile bool good = false;
    begin(NO_ANSWER, 1000000);
    if (!setjmp(hangs)) {
        while (frames < 10 * 60 * 60) frame();
        good = starts >= 30 && starts <= 50; // now and then, for each one holds the ARM7
        snprintf(more, sizeof(more), ": %d starts in 10 minutes", starts);
    }
    check("it never answers", good, more);

    for (int k = 0; k < 2; k++) {
        begin(k ? HALF : NO_ANSWER, 1000000);
        good = false;
        if (!setjmp(hangs)) {
            for (int i = 0; i < 20; i++) frame();
            shared.reqMode = WIFIMODE_DISABLED;
            frame();
            good = shared.curMode == WIFIMODE_DISABLED && !interrupts;
            int before = starts;
            for (int i = 0; i < 1200; i++) frame();
            good = good && starts == before;
            fault = WELL;
            shared.reqMode = WIFIMODE_NORMAL;
            for (int i = 0; i < 5; i++) frame();
            good = good && shared.curMode == WIFIMODE_NORMAL;
        }
        check(k ? "turned off while it says nothing, and on again" : "turned off while it refuses, and on again", good, "");
    }

    begin(FLOOD, 1);
    good = false;
    if (!setjmp(hangs)) {
        for (int i = 0; i < 10; i++) frame();
        int before = good_packets;
        frame(); // no interrupt comes for the ones left
        good = shared.curMode == WIFIMODE_NORMAL && good_packets > before;
        fault = WELL; // the last one
        frame();
        good = good && !pending();
    }
    check("packets that never end leave time for the rest, and none stays", good, "");
    if (failed) printf("%d failed\n", failed);
    return failed != 0;
}
#endif