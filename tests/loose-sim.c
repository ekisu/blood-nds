// loose-sim: a made-up Wi-Fi card, two access points of one network and the time, for tests/loose. What is
// tried is DSWifi's own search, choice, states and handshake, and how the lab and a program join again.
#include <nds.h>
#include <dswifi9.h>

void turn(void); // one frame

#ifdef PROGRAM
// ---- A program: sdk/runtime/arm9/net.c ----

typedef int WifiWatch;
static WifiWatch watch;
static void (*net_frame)(void);
static bool gone;
#define COTHREAD_DETACHED 0
#define IRQ_VBLANK 0
#define Wifi_CheckInit() 1
#define Wifi_InitDefault(x) 1
u32 Wifi_GetIP(void);
#define Wifi_GetIPv6(addr) false
static void alive(void) {}
static void cothread_yield_irq(int x) { turn(); }
static void wifi_watch_end(WifiWatch *w) {}
static void keep_name_servers(void) {}
static void watch_wifi(void) {
    if (Wifi_GetIP()) return;
    gone = true;
    net_frame = NULL;
    Wifi_DisconnectAP();
}
#include "net_part.h"
bool sim_dsi = true;
#define isDSiMode() sim_dsi
#define NDS_DSI true
#include "link_part.h"

void program_begin(void) { gone = false; net_frame = NULL; }
u32 program_link(u32 *out, u32 room) { return nds_net_link(out, room); }
void program_turn(void) {
    if (!online()) { join(20, NULL); return; }
    turn();
    if (net_frame) net_frame();
}

#else
#include <setjmp.h>
#include <stdlib.h>
#include "common/wifi_shared.h"
#include "arm7/twl/ath/wmi.h"
#include "link_head.h"

void Wifi_TWL_Update(void);
void data_handle_auth(u8 *, u32, const u8 *, const u8 *);
void wmi_handle_pkt(u16, u8 *, u32, u32);
void program_begin(void);
void program_turn(void);
u32 program_link(u32 *out, u32 room);
extern bool sim_dsi;
void forget_all(void);

static int now; // frames

// ---- What DSWifi asks of the rest ----

u32 REG_IME;
static Wifi_MainStruct shared;
volatile Wifi_MainStruct *WifiData = &shared;
bool wifi_lwip_enabled = true;
static int with_address; // frames since the address came

unsigned sim_time(void) { return 1000 + now / 60; }
u32 SLasm_Acquire(volatile u32 *lock, u32 v) { *lock = 1; return 0; }
u32 SLasm_Release(volatile u32 *lock, u32 v) { *lock = 0; return 0; }
void Wifi_RandomAddEntropy(u32 x) {}
u32 Wifi_Random(void) { static u32 s = 7; return s = s * 1664525 + 1013904223; }
int Wifi_GetWfcAccessPointIndex(const void *ssid, size_t n) { return n == 4 && !memcmp(ssid, "home", 4) ? 0 : -1; }
void Wifi_TWL_Start(void) {}
void Wifi_TWL_Stop(void) {}
void Wifi_TWL_TxArm9QueueFlush(void) {}
void Wifi_ScanMode(void) { WifiData->reqMode = WIFIMODE_SCAN; }
void Wifi_InternetMode(void) { WifiData->reqMode = WIFIMODE_NORMAL; }
void Wifi_SetIP(u32 a, u32 b, u32 c, u32 d, u32 e) {}
u32 Wifi_GetStats(int k) { return WifiData->stats[k]; }
u32 Wifi_GetIP(void) { return with_address > 6 ? 0x0201a8c0 : 0; }
void wifi_netif_set_up(void) {}
bool wifi_using_dhcp(void) { return true; }
u32 wifi_get_ip(void) { return Wifi_GetIP(); }
u32 wifi_get_dns(int i) { return Wifi_GetIP(); }
bool wifi_get_ip6(void *a) { return false; }
bool wifi_card_initted(void) { return true; }
void wifi_card_poll(void) {}
// A card that always starts; tests/card has the others
bool wifi_card_up(void) { return true; }
void wifi_card_look(void) {}
bool wifi_card_behind(void) { return false; }
u32 wifi_card_read_intern_word(u32 a) { return 0; }
void wifi_card_write_intern_word(u32 a, u32 b) {}
u32 wifi_card_host_interest_addr(void) { return 0; }
u32 wifi_card_read_func1_u32(u32 a) { return 0; }
void wifi_card_write_func1_u32(u32 a, u32 b) {}
void data_send_pkt(u8 *p, u32 n) {}
void data_send_pkt_idk(u8 *p, u32 n) {}
void wpa_calc_pmk(const char *a, const char *b, u8 *pmk) { pmk[0] = 1; }
void wpa_calc_mic(const u8 *a, const u8 *b, u32 c, u8 *mic) { memset(mic, 0, 16); }
bool wpa_check_mic(const u8 *a, u8 *b, u32 c, u8 *mic) { return true; } // tests/mic is for that
void wpa_calc_ptk(const u8 *a, const u8 *b, const u8 *nonce, const u8 *d, const u8 *e, void *ptk) { memset(ptk, 0, 64); memcpy(ptk, nonce, 16); }
void wpa_decrypt_gtk(const u8 *a, const u8 *b, u32 c, void *gtk) { memset(gtk, 0, 38); ((u8 *)gtk)[3] = 1; ((u8 *)gtk)[6] = 9; }

// ---- The card and the access points ----

typedef enum { HOLDS, LETS_GO, BAD_KEYS, LOSES_ADDRESS, NO_ADDRESS, SILENT } Fault;
typedef struct { u8 mac[6], channel; int signal; bool there; Fault fault; unsigned joins; int unheard, refuses; } Point; // unheard: laps of the search until it is heard; refuses: joins until it takes the console, and it is slow to say no

static Point points[2];
static int on; // the one the console is in, or -1
static enum { NOTHING, TAKEN, FIRST_MESSAGE, THIRD_MESSAGE, JOINED, DONE } step;
static int step_at, scan_channel, scan_end;
static bool asked_to_leave;

static void event(int id, const void *data, int n) { u8 b[256] = {0}; memcpy(b, data, n); wmi_handle_pkt(id, b, n, 0); }
static void end_of_link(int reason) {
    u8 b[12] = {0};
    if (on >= 0) memcpy(b + 2, points[on].mac, 6);
    b[8] = reason;
    on = -1; step = NOTHING;
    event(WMI_DISCONNECT_EVENT, b, sizeof(b));
}
static void beacon(const Point *p) {
    struct __attribute__((packed)) { u16 mhz; u8 kind, snr; s16 rssi; u8 mac[6]; u32 mask; u64 time; u16 every, can; u8 elements[28]; } b = {
        2412 + (p->channel - 1) * 5, 0, 40, p->signal, {0}, 0, 0, 100, 0x10,
        // The name, and WPA2 with AES
        {0, 4, 'h', 'o', 'm', 'e', 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0}};
    memcpy(b.mac, p->mac, 6);
    event(WMI_BSS_INFO_EVENT, &b, sizeof(b));
}
static void handshake(u16 info) {
    static u32 count; // each message has a higher one
    u8 b[99] = {0, 3, 0, 95, 2, info >> 8, info};
    count++;
    for (int i = 0; i < 4; i++) b[16 - i] = count >> 8 * i;
    data_handle_auth(b, sizeof(b), points[on].mac, points[on].mac);
}

// What the ARM7 asks of the card
void wmi_send_pkt(u16 id, u8 ack, const void *data, u16 n) {
    const u8 *p = data;
    if (id == WMI_SET_CHANNEL_PARAMS_CMD) { u16 mhz; memcpy(&mhz, p + 4, 2); scan_channel = (mhz - 2412) / 5 + 1; }
    if (id == WMI_START_SCAN_CMD) scan_end = now + 3;
    if (id == WMI_DISCONNECT_CMD) asked_to_leave = true;
    if (id == WMI_CONNECT_CMD) for (int i = 0; i < 2; i++) if (!memcmp(p + 8 + 32 + 2, points[i].mac, 6)) {
        points[i].joins++;
        if (points[i].there && points[i].fault != SILENT) { on = i; step = TAKEN; step_at = now + (points[i].refuses > 0 ? 105 : 4); }
    }
}
static void card(void) {
    if (asked_to_leave) { asked_to_leave = false; end_of_link(3); }
    if (scan_end && now >= scan_end) {
        scan_end = 0;
        for (int i = 0; i < 2; i++) if (points[i].there && points[i].channel == scan_channel && points[i].unheard-- <= 0) beacon(points + i);
        event(WMI_SCAN_COMPLETE_EVENT, "\0\0\0", 4);
    }
    if (on < 0 || step == DONE || now < step_at) return;
    step_at = now + 2;
    switch (step) {
    case TAKEN:
        if (points[on].refuses > 0) { points[on].refuses--; end_of_link(4); return; }
        event(WMI_CONNECT_EVENT, "", 1); step = FIRST_MESSAGE; break;
    case FIRST_MESSAGE: handshake(0x008A); step = THIRD_MESSAGE; break;
    case THIRD_MESSAGE: handshake(0x13CA); step = JOINED; step_at = now + 60 + (Wifi_Random() >> 8) % 60; break; // what is wrong shows 1 to 2 s later
    case JOINED: {
        step = DONE;
        u32 bad_keys = 8;
        if (points[on].fault == LETS_GO) end_of_link(4);
        else if (points[on].fault == BAD_KEYS) event(WMI_TARGET_ERROR_REPORT_EVENT, &bad_keys, 4); // DSWifi itself lets go
        else if (points[on].fault == LOSES_ADDRESS) with_address = -1000000;
        break;
    }
    default: break;
    }
}

// ---- The lab: apps/lab/lab.c ----

typedef int WifiWatch;
static WifiWatch watch;
static u32 frames, losses, seconds_lost;
static bool dropped, restarted;
static char ready_at[60];
struct stat { int x; };
struct in_addr { u32 s_addr; };
static void frame(void) { turn(); frames++; }
static void state(const char *a, const char *b) {}
static void note(const char *a, ...) {}
static void remember(const char *text) {}
static bool file_there(const char *a, void *b) { return false; }
static const char *inet_ntoa(struct in_addr a) { return ""; }
static void restart(const char *path) { restarted = true; }
static bool wifi_lost(WifiWatch *w) { return !Wifi_GetIP(); }
static void wifi_watch_end(WifiWatch *w) {}
static int open_listener(void) { return 0; }
static void close(int fd) {}
#include "lab_part.h"

// ---- The scenes ----

static jmp_buf time_is_up;
static int length, first, without, longest, this_time;
static void (*change)(void);

void turn(void) {
    now++;
    card();
    Wifi_TWL_Update();
    with_address = WifiData->curMode == WIFIMODE_CONNECTED && !(on >= 0 && points[on].fault == NO_ADDRESS) ? with_address + 1 : 0;
    if (change) change();
    if (Wifi_GetIP()) { if (!first) first = now; this_time = 0; }
    else if (first) { without++; if (++this_time > longest) longest = this_time; }
    if (now >= length) longjmp(time_is_up, 1);
}
static void begin(void) {
    memset(&shared, 0, sizeof(shared));
    shared.flags7 = WFLAG_ARM7_ACTIVE;
    shared.reqFlags = WFLAG_REQ_DSI_MODE;
    shared.reqMode = WIFIMODE_NORMAL;
    shared.wfc_number_of_configs = 1;
    memcpy((void *)shared.wfc[0].ssid, "home", 4);
    shared.wfc[0].ssid_len = 4;
    shared.wfc[0].security.pmk[0] = 1;
    wmi_init();
    static const struct __attribute__((packed)) { u8 a, n; u16 mhz[11]; } channels = {0, 11, {2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462}};
    event(WMI_GET_CHANNEL_LIST_RESP, &channels, sizeof(channels));
    on = -1; step = NOTHING;
    now = scan_end = with_address = first = without = longest = this_time = 0;
    asked_to_leave = restarted = dropped = false;
    frames = losses = seconds_lost = up_at = bad_keys = ends = loose = loose_since = 0;
    forget_all();
    program_begin();
}

static int failed;
enum { ANY, SECOND };
// MOST is how many seconds may pass without a network after the first time there is one
static void scene(const char *name, int seconds, Point a, Point b, void (*what_changes)(void), int most, int ends_in, bool restarts) {
    for (volatile int lab = 1; lab >= 0; lab--) {
        begin();
        points[0] = a; points[1] = b;
        length = seconds * 60;
        change = what_changes;
        if (!setjmp(time_is_up)) {
            if (lab) { connect_wifi(frames); for (;;) lab_turn(); }
            else for (;;) program_turn();
        }
        bool good = first && without <= most * 60 && (ends_in == ANY || on == 1) && restarted == (lab && restarts);
        printf("%s %-7s %s: ", good ? "ok    " : "FAILED", lab ? "lab" : "program", name);
        if (first) printf("joined after %.1f s, then %.1f of %d s without, at most %.1f in a row", first / 60.0, without / 60.0, seconds, longest / 60.0);
        else printf("never joined in %d s", seconds);
        printf("; asked %u and %u times%s\n", points[0].joins, points[1].joins, restarted ? "; restarted" : "");
        failed += !good;
    }
}
static void one_loss(void) { if (now == 90 * 60 && on >= 0) end_of_link(1); }
static void heals(void) { if (now == 60 * 60) points[0].fault = HOLDS; }
static void second_appears(void) { points[1].there = now > 60 * 60; }
// It refuses now and then, and the program leaves the network and joins again
static void refuses_again(void) { if (now % (20 * 60) == 0 && now <= 100 * 60) { points[1].refuses = 1; Wifi_DisconnectAP(); } }
static void both_go_and_return(void) {
    points[0].there = points[1].there = now < 60 * 60 || now > 120 * 60;
    if (now == 60 * 60) end_of_link(1);
}

// nds.Wifi.link(): what nds_net_link reads from the real structures of DSWifi
static void check(const char *name, bool good) { printf("%s program link: %s\n", good ? "ok    " : "FAILED", name); failed += !good; }
static void links(Point a, Point b) {
    _Static_assert(offsetof(WifiHead, ap) == offsetof(Wifi_MainStruct, curAp), "net.c has the beginning of Wifi_MainStruct wrong");
    u32 got[7], before;
    begin();
    points[0] = a; points[1] = b;
    length = 600 * 60;
    change = NULL;
    if (setjmp(time_is_up)) { check("joined", false); return; }
    check("nothing before joining", !program_link(got, 7));
    while (!program_link(got, 7)) program_turn();
    check("the channel and dBm of the strongest", program_link(got, 7) == 2 && on == 1 && got[0] == 11 && (int)got[1] - 65536 == -45);
    check("no room, no answer", !program_link(got, 6));
    points[0].signal = -30;
    beacon(&points[0]);
    check("a beacon of another access point changes nothing", program_link(got, 7) && got[0] == 11 && (int)got[1] - 65536 == -45);
    points[1].signal = -63;
    beacon(&points[1]);
    check("a beacon of this one changes the signal", program_link(got, 7) && (int)got[1] - 65536 == -63);
    shared.stats[WSTAT_RXQUEUEDPACKETS] = 1; shared.stats[WSTAT_RXQUEUEDLOST] = 2;
    shared.stats[WSTAT_TXQUEUEDPACKETS] = 3; shared.stats[WSTAT_TXQUEUEDREJECTED] = 0xffffffff;
    check("the counters in order", program_link(got, 7) && got[2] == 1 && got[3] == 2 && got[4] == 3 && got[5] == 0xffffffff);
    before = got[6];
    points[1].there = false;
    end_of_link(1);
    for (int i = 0; i < 3; i++) program_turn();
    while (!program_link(got, 7)) program_turn();
    check("after a loss, the other one's channel and signal", on == 0 && got[0] == 1 && (int)got[1] - 65536 == -30);
    check("the loss is counted and the packets stay", got[6] > before && got[2] == 1);
    shared.rssi = 99;
    for (int i = 0; i < WIFI_MAX_AP; i++) shared.aplist[i].rssi = 0;
    check("no signal until one is measured", program_link(got, 7) && got[1] == 0 && got[0] == 1);
    for (int i = 0; i < WIFI_MAX_AP; i++) shared.aplist[i].rssi = 200;
    sim_dsi = false;
    check("a DS: raw units and no disconnections", program_link(got, 7) == 1 && got[1] - 65536 == 200 && got[6] == 0);
    sim_dsi = true;
    memset(shared.aplist, 0, sizeof(shared.aplist));
    check("out of the list, no signal", program_link(got, 7) && got[1] == 0 && got[0] == 1);
}

int main(void) {    const Point weak = {{2, 0, 0, 0, 0, 1}, 1, -70, true, HOLDS}, good = {{2, 0, 0, 0, 0, 11}, 11, -45, true, HOLDS};
    Point none = good, bad = weak, near = weak, late = good;
    none.there = false;
    bad.fault = LETS_GO;
    near.signal = -20;
    late.unheard = 1;
    scene("both hold", 300, weak, good, NULL, 0, SECOND, false);
    scene("the strong one is not heard at first", 300, weak, late, NULL, 0, SECOND, false);
    scene("only the weak one is there", 300, weak, none, NULL, 0, ANY, false);
    scene("the weak one lets go", 360, bad, good, NULL, 8, SECOND, false);
    near.fault = LETS_GO;
    scene("the strong one lets go", 360, near, good, NULL, 20, SECOND, false);
    near.fault = BAD_KEYS;
    scene("the strong one has bad keys", 360, near, good, NULL, 20, SECOND, false);
    near.fault = LOSES_ADDRESS;
    scene("the strong one takes the address back", 360, near, good, NULL, 20, SECOND, false);
    near.fault = SILENT;
    scene("the strong one says nothing", 360, near, good, NULL, 20, SECOND, false);
    near.fault = NO_ADDRESS;
    scene("the strong one gives no address", 360, near, good, NULL, 60, SECOND, false);
    Point refuses = good;
    refuses.refuses = 1;
    scene("the strong one refuses once", 300, weak, refuses, NULL, 0, SECOND, false);
    scene("the strong one refuses now and then", 300, weak, good, refuses_again, 40, SECOND, false);
    near.fault = HOLDS;
    near.refuses = 1000000;
    scene("the strong one refuses always", 300, near, good, NULL, 0, SECOND, false);
    scene("the only one lets go, always", 360, bad, none, NULL, 330, ANY, true);
    scene("the only one lets go, for 60 s", 360, bad, none, heals, 90, ANY, false);
    scene("another appears after 60 s", 360, bad, none, second_appears, 100, SECOND, false);
    scene("one loss, with one", 300, weak, none, one_loss, 6, ANY, false);
    scene("one loss, with two", 300, weak, good, one_loss, 6, SECOND, false);
    scene("both go away for 60 s", 300, weak, good, both_go_and_return, 85, ANY, false);
    links(weak, good);
    if (failed) printf("%d failed\n", failed);
    return failed != 0;
}
#endif
