// What the console does with the messages of a WPA2 handshake: DSWifi's own wmi.twl.c and wpa.twl.c, with a
// made-up card. The messages come from tests/mic-vectors.h, made with OpenSSL. Run by tests/mic.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <nds.h>
#include <dswifi_common.h>
#include "arm7/ipc.h"
#include "arm7/twl/ath/wmi.h"
#include "arm7/twl/ath/wpa_keys.h"
#include "arm7/twl/card.h"
#include "arm7/twl/ieee/wpa.h"
#include "mic-vectors.h"

void data_handle_auth(u8 *pkt_data, u32 len, const u8 *dev_bssid, const u8 *ap_bssid);

static Wifi_MainStruct shared;
volatile Wifi_MainStruct *WifiData = &shared;

// ---- the card: it keeps the keys it is given and the messages it is told to send ----
static struct { int own, group; u8 own_key[16], group_key[16], group_rsc[8], group_at; } card;
static struct { int n; u32 len; u8 last[256]; } said;
void wmi_send_pkt(u16 type, u8 ack, const void *data, u16 len) {
    (void)ack; (void)len;
    const u8 *p = data;
    if (type != WMI_ADD_CIPHER_KEY_CMD) return;
    if (p[2]) { card.group++; card.group_at = p[0]; memcpy(card.group_rsc, p + 4, 8); memcpy(card.group_key, p + 12, 16); }
    else { card.own++; memcpy(card.own_key, p + 12, 16); }
}
void data_send_pkt(const u8 *p, u32 len) {
    if (len < 24 || len - 24 > sizeof(said.last)) return; // DSWifi sends two empty bytes after the keys
    said.n++; said.len = len - 24; memcpy(said.last, p + 24, len - 24);
}
void data_send_pkt_idk(const u8 *p, u32 len) { (void)p; (void)len; }
static int random_at;
u32 Wifi_Random(void) { int i = random_at++; return 0x40 * (i / 32 + 1) + i % 32; }
void Wifi_AccessPointAdd() {}
void Wifi_AccessPointTick(void) {}
void wifi_card_write_func1_u32(u32 a, u32 v) { (void)a; (void)v; }
u32 wifi_card_read_func1_u32(u32 a) { (void)a; return 0; }
u32 wifi_card_host_interest_addr(void) { return 0; }
u32 wifi_card_read_intern_word(u32 a) { (void)a; return 0; }
void wifi_card_write_intern_word(u32 a, u32 v) { (void)a; (void)v; }

void mbedtls_memory_buffer_alloc_init(unsigned char *heap, size_t len) { (void)heap; (void)len; } // malloc serves here

// ---- the tests ----
static const char *test;
static int wrong;
#define IS(what, ok) do { if (!(ok)) { printf("%s: %s\n", test, what); wrong++; } } while (0)
#define REFUSED(n) ((shared.stats[WSTAT_HW_1B6] >> ((n) * 8)) & 255)
enum { SHORT, REPEATED, FALSE_MIC };

static u8 room[2048];
static void event(int what) { u8 e[64] = {0}; wmi_handle_pkt(what, e, sizeof(e), 0); }
static void begin(const char *name) {
    test = name;
    event(WMI_DISCONNECT_EVENT);
    memset(&card, 0, sizeof(card)); memset(&said, 0, sizeof(said)); memset(&shared, 0, sizeof(shared));
    random_at = 0;
    WifiData->curAp.security_type = AP_SECURITY_WPA2;
    WifiData->curAp.group_crypt_type = AP_CRYPT_AES;
    memcpy((void *)WifiData->curApSecurity.pmk, pmk, 32);
    wmi_connect();
    event(WMI_CONNECT_EVENT);
}
// As the card gives it: two bytes off a multiple of 4, and with what a packet leaves after it.
static void hear_len(const u8 *m, u32 whole, u32 len) {
    memset(room, 0xA5, sizeof(room));
    memcpy(room + 30, m, whole);
    data_handle_auth(room + 30, len, sta, ap);
}
#define HEAR(m) hear_len(m, sizeof(m), sizeof(m))
#define SAID(count, m) (said.n == (count) && said.len == sizeof(m) && !memcmp(said.last, m, sizeof(m)))
#define JOINED(tk, gk) (card.own_key[0] == (tk)[0] && !memcmp(card.own_key, tk, 16) && !memcmp(card.group_key, gk, 16))
static void join(void) { HEAR(m1); HEAR(m3); }

static void good(void) {
    begin("a right router");
    HEAR(m1); IS("message 2 is right", SAID(1, say2)); IS("and no key goes in yet", !card.own && !card.group);
    IS("nor is it joined", !wmi_handshake_done());
    HEAR(m3); IS("message 4 is right", SAID(2, say4)); IS("both keys go in", card.own == 1 && card.group == 1 && JOINED(tk1, g1));
    IS("with the router's count and place", !memcmp(card.group_rsc, rsc, 8) && card.group_at == 1); IS("it is joined", wmi_handshake_done());
    HEAR(group2); IS("the new group key is answered", SAID(3, say_group2)); IS("and goes in alone", card.own == 1 && card.group == 2 && JOINED(tk1, g2) && card.group_at == 2);
    HEAR(group3); IS("and one more", said.n == 4 && card.group == 3 && JOINED(tk1, g3));
    IS("nothing is refused", !shared.stats[WSTAT_HW_1B6]);

    begin("an answer that was lost, so message 3 comes again");
    HEAR(m1); HEAR(m3); HEAR(m3_again);
    IS("it is answered again", SAID(3, say4_again)); IS("with no key twice", card.own == 1 && card.group == 1); IS("nothing is refused", !shared.stats[WSTAT_HW_1B6]);
    HEAR(group2); IS("and the group's key still changes", JOINED(tk1, g2));

    begin("message 1 twice, and message 3 for the first answer");
    HEAR(m1); HEAR(m1_again); IS("the answer has the same number", SAID(2, say2_again));
    HEAR(m3); IS("it joins", JOINED(tk1, g1) && wmi_handshake_done());

    begin("message 3 that answers an older message 1 than the last");
    HEAR(m1); HEAR(m1_again); HEAR(m3_first); IS("it joins", JOINED(tk1, g1));

    begin("a count that begins at 0");
    HEAR(m1_reset); HEAR(m3_zero); IS("it joins", JOINED(tk1, g1));

    begin("the version of the frame is 2"); HEAR(m1); HEAR(m3_v2); IS("it joins", JOINED(tk1, g1));

    begin("padding after the message");
    hear_len(m1, sizeof(m1), sizeof(m1) + 29); hear_len(m3, sizeof(m3), sizeof(m3) + 29); hear_len(group2, sizeof(group2), sizeof(group2) + 1);
    IS("it joins and changes the group's key", JOINED(tk1, g2)); IS("nothing is refused", !shared.stats[WSTAT_HW_1B6]);

    begin("a long message 3"); HEAR(m1); HEAR(big); IS("it joins", JOINED(tk1, g1));
    begin("a group message with a nonce and a key length"); join(); HEAR(group_nonce); IS("the key changes", JOINED(tk1, g2));

    begin("a new handshake while joined");
    join(); HEAR(group2); HEAR(m1_new); IS("the old keys stay until message 3", card.own == 1);
    HEAR(m3_new); IS("the new own key goes in", card.own == 2 && !memcmp(card.own_key, tk2, 16)); IS("nothing is refused", !shared.stats[WSTAT_HW_1B6]);

    begin("joining again after the router let go, with its count back at the start");
    join(); HEAR(group2); event(WMI_DISCONNECT_EVENT); wmi_connect(); event(WMI_CONNECT_EVENT); random_at = 0;
    HEAR(m1_reset); HEAR(m3_reset); IS("both keys go in again", card.own == 2 && JOINED(tk1, g1)); IS("nothing is refused", !shared.stats[WSTAT_HW_1B6]);

    begin("message 1 before the card says it is connected");
    event(WMI_DISCONNECT_EVENT); random_at = 0; wmi_connect(); HEAR(m1); event(WMI_CONNECT_EVENT); HEAR(m3);
    IS("it joins", JOINED(tk1, g1));
}

static void bad(void) {
    u8 m[sizeof(m3)];
    begin("somebody without the password: a message 3 made up"); HEAR(m1); HEAR(m3_stranger);
    IS("no key goes in", !card.own && !card.group); IS("no answer", said.n == 1); IS("it is not joined", !wmi_handshake_done()); IS("it is counted", REFUSED(FALSE_MIC) == 1);
    HEAR(m3); IS("and the right router still joins", JOINED(tk1, g1));

    begin("a router with another password"); HEAR(m1); HEAR(m3_other_password);
    IS("no key goes in", !card.own && !card.group); IS("it is not joined", !wmi_handshake_done());

    begin("message 3 with one bit changed");
    int in = 0;
    for (u32 i = 0; i < sizeof(m3) * 8; i++) {
        begin(test); HEAR(m1);
        memcpy(m, m3, sizeof(m)); m[i / 8] ^= 1 << (i % 8); HEAR(m);
        if (card.own || card.group || said.n != 1 || wmi_handshake_done()) in++;
    }
    if (in) printf("%s: %d of %d such messages are taken\n", test, in, (int)sizeof(m3) * 8);
    IS("none is taken", !in);

    begin("a group message with one bit changed"); in = 0;
    for (u32 i = 0; i < sizeof(group2) * 8; i++) {
        begin(test); join();
        u8 g[sizeof(group2)]; memcpy(g, group2, sizeof(g)); g[i / 8] ^= 1 << (i % 8); HEAR(g);
        if (card.group != 1 || said.n != 2) in++;
    }
    if (in) printf("%s: %d of %d such messages are taken\n", test, in, (int)sizeof(group2) * 8);
    IS("none is taken", !in);

    begin("messages heard before, sent again");
    join(); HEAR(m3); IS("message 3 is not answered", said.n == 2);
    HEAR(group2); HEAR(group3); HEAR(group2);
    IS("the old group key does not come back", JOINED(tk1, g3)); IS("they are counted", REFUSED(REPEATED) == 2);

    begin("a message 1 of somebody else while joined");
    join(); HEAR(m1_stranger); IS("the keys in the card stay", card.own == 1 && JOINED(tk1, g1));
    HEAR(group2); IS("and the router can still change the group's", JOINED(tk1, g2));

    begin("a message 1 and a message 3 of somebody else while joined");
    join(); HEAR(m1_stranger); HEAR(m3_stranger); IS("the keys in the card stay", card.own == 1 && JOINED(tk1, g1));

    begin("a group message before any handshake"); HEAR(group2); IS("nothing goes in or out", !card.group && !said.n);
    begin("message 3 before message 1"); HEAR(m3); IS("nothing goes in or out", !card.own && !said.n);

    begin("messages cut short"); in = 0;
    for (u32 n = 0; n < sizeof(m3); n++) { begin(test); HEAR(m1); hear_len(m3, n, n); if (card.own || said.n != 1) in++; }
    IS("none is taken", !in); IS("the last was counted", REFUSED(SHORT) == 1);
    begin("a length below nothing"); hear_len(m1, 0, (u32)-20); IS("nothing goes out", !said.n);
    begin("a key longer than its message"); HEAR(m1); memcpy(m, m3, sizeof(m)); m[97] = 0x40; HEAR(m); IS("nothing goes in", !card.own && said.n == 1);
}

int main(int argc, char **argv) {
    (void)argv;
    wpa_mbedtls_init();
    good();
    int refused = wrong;
    bad();
    if (argc > 1) printf("wrong with a right router: %d, with others: %d\n", refused, wrong - refused);
    if (!wrong) puts("the Wi-Fi takes only what the router signed");
    return wrong != 0;
}