// tcp-sim: lwIP as nix/dswifi.patch sets it, in made-up time, against a peer over a made-up link. It tells what a
// change of lwIP's timers does to a game and to a file on good, slow, unsteady and lossy networks.
//   tcp-sim WORK LINK SEED   WORK: game, up or down. LINK: a name of links[].
// Game: the ms that half of the answers, 99 of 100 and all took, how many of 1000 took 600 ms or more. A file: the ms it
// took, and three 0. Then the packets sent, the bytes sent again, the packets and bytes sent again that had not been
// lost, and 1 when the connection broke. "Needless" of a file that comes is all that the peer sent again.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lwip/init.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/ip4.h"
#include "lwip/inet_chksum.h"

static u32_t now;
u32_t sys_now(void) { return now; }

// ---- the link: one way delay, random part of it, loss, outages, spikes and speed ----
typedef struct { const char *name; u32_t delay, jitter; double loss; u32_t out_every, out_long, spike_every, spike; u32_t speed, room, more; } LinkOf; // more: added to the delay after 20 s, for good
static const LinkOf links[] = {
    {"good", 5, 2, 0}, {"loss1", 5, 2, .01}, {"loss5", 5, 2, .05}, {"loss15", 5, 2, .15},
    {"hiccup120", 5, 2, 0, 8000, 120}, {"out400", 5, 2, 0, 10000, 400}, {"out1000", 5, 2, 0, 15000, 1000}, {"out1500", 5, 2, 0, 15000, 1500}, {"out2000", 5, 2, 0, 20000, 2000}, {"out3000", 5, 2, 0, 25000, 3000},
    {"rtt150", 75, 5, 0}, {"rtt400", 200, 10, 0}, {"rtt800", 400, 10, 0}, {"rtt150loss5", 75, 5, .05}, {"rtt400loss5", 200, 10, .05},
    {"jitter250", 10, 125, 0}, {"jitter600", 20, 300, 0}, {"jitter250loss2", 10, 125, .02},
    {"spike300", 5, 2, 0, 0, 0, 4000, 300}, {"spike600", 5, 2, 0, 0, 0, 4000, 600}, {"spike1000", 5, 2, 0, 0, 0, 8000, 1000}, {"spike1500", 5, 2, 0, 0, 0, 8000, 1500},
    {"step300", 5, 2, 0, 0, 0, 0, 0, 0, 0, 150}, {"step800", 5, 2, 0, 0, 0, 0, 0, 0, 0, 400}, {"step2000", 5, 2, 0, 0, 0, 0, 0, 0, 0, 1000},
    {"slow8k", 30, 5, 0, 0, 0, 0, 0, 8000, 32000}, {"slow2k", 50, 5, 0, 0, 0, 0, 0, 2000, 16000}, {"slow4k", 40, 5, 0, 0, 0, 0, 0, 4000, 32000}, {"slow8kloss2", 30, 5, .02, 0, 0, 0, 0, 8000, 32000},
};
static const LinkOf *k;
typedef struct Packet { struct Packet *next; u32_t at, len; u8_t data[1600]; } Packet;
static Packet *way[2]; // 0 to the peer, 1 to the console
static u32_t free_at[2], last_at[2];
static double chance(void) { return (rand() >> 4) / (double)((RAND_MAX >> 4) + 1.0); }
// True when it was lost.
static int put(int to, const u8_t *data, u32_t len) {
    int out = k->out_every && now >= 600 && (now - 600) % k->out_every < k->out_long;
    if (out || chance() < k->loss) return 1;
    u32_t start = now;
    if (k->speed) {
        if (free_at[to] < now) free_at[to] = now;
        if ((u64_t)(free_at[to] - now) * k->speed / 1000 > k->room) return 1;
        free_at[to] += (len + 14) * 1000 / k->speed + 1;
        start = free_at[to];
    }
    u32_t at = start + k->delay + (now >= 20000 ? k->more : 0) + (k->jitter ? (u32_t)(chance() * k->jitter) : 0);
    if (k->spike_every && now % k->spike_every < k->spike) { u32_t end = now - now % k->spike_every + k->spike; if (at < end) at = end; }
    if (at < last_at[to]) at = last_at[to]; // a queue keeps its order
    last_at[to] = at;
    Packet *p = malloc(sizeof(*p)), **e = &way[to];
    p->next = NULL; p->at = at; p->len = len;
    memcpy(p->data, data, len);
    while (*e) e = &(*e)->next;
    *e = p;
    return 0;
}

// ---- what is counted ----
#define MOST (4 * 1024 * 1024)
static u8_t passed[MOST];          // bytes of ours that the link did not lose, by their place
static u32_t base, sent_packets, sent_bytes, again_bytes, needless_bytes, needless_packets;

static err_t output(struct netif *n, struct pbuf *p, const ip4_addr_t *to) {
    (void)n; (void)to;
    u8_t raw[1600];
    u32_t len = pbuf_copy_partial(p, raw, sizeof raw, 0);
    int head = (raw[0] & 15) * 4, off = head + (raw[head + 12] >> 4) * 4;
    u32_t seq = lwip_ntohl(*(u32_t *)(raw + head + 4)), data = len - off;
    static u32_t high;
    if (raw[head + 13] & 2) base = high = seq + 1;
    int lost = put(0, raw, len);
    sent_packets++; sent_bytes += len;
    if (data) {
        u32_t from = seq - base, already = 0;
        for (u32_t i = from; i < from + data && i < MOST; i++) { already += passed[i]; if (!lost) passed[i] = 1; }
        if (seq + data <= high) again_bytes += data; else high = seq + data;
        if (already == data) { needless_bytes += data; needless_packets++; }
    }
    return ERR_OK;
}

// ---- the peer: acknowledges as Linux does, and sends again after 200 ms at least ----
static struct {
    int state; u32_t rcv, snd_una, snd_nxt, iss, end, rto, timer, srtt, var, timed, timed_seq; int dup, held;
    u32_t ack_at, recover;
    u8_t have[70000];              // what came out of order, by its place after rcv
    u16_t port, ours;
} peer;
static u8_t text[MOST];
static u32_t peer_packets, peer_again;
static int peer_echo, peer_window = 20 * 1400;
static u32_t came;                  // bytes the peer has in order
static void peer_send(u8_t flags, u32_t seq, u32_t len) {
    u8_t raw[1600] = {0};
    struct ip_hdr *ip = (void *)raw; struct tcp_hdr *t = (void *)(raw + 20);
    IPH_VHL_SET(ip, 4, 5); IPH_LEN_SET(ip, lwip_htons(40 + len)); IPH_TTL_SET(ip, 64); IPH_PROTO_SET(ip, 6);
    ip->src.addr = PP_HTONL(0x0A000002); ip->dest.addr = PP_HTONL(0x0A000001);
    IPH_CHKSUM_SET(ip, inet_chksum(ip, 20));
    t->src = lwip_htons(peer.port); t->dest = lwip_htons(peer.ours); t->seqno = lwip_htonl(seq); t->ackno = lwip_htonl(peer.rcv);
    TCPH_HDRLEN_FLAGS_SET(t, 5, flags); t->wnd = lwip_htons(64000);
    struct pbuf *p = pbuf_alloc(PBUF_RAW, 20 + len, PBUF_RAM);
    memcpy(p->payload, t, 20 + len);
    ip4_addr_t a = {ip->src.addr}, b = {ip->dest.addr};
    t->chksum = inet_chksum_pseudo(p, 6, 20 + len, &a, &b);
    pbuf_free(p);
    peer_packets++;
    put(1, raw, 40 + len);
    if (flags & TCP_ACK) { peer.ack_at = 0; peer.held = 0; }
}
static void peer_go(void) {
    while (peer.state == 2 && peer.snd_nxt < peer.end && peer.snd_nxt - peer.snd_una < (u32_t)peer_window) {
        u32_t n = LWIP_MIN(1400, peer.end - peer.snd_nxt);
        if (!peer.timed) { peer.timed = now; peer.timed_seq = peer.snd_nxt; }
        if (!peer.timer) peer.timer = now + peer.rto;
        peer_send(TCP_ACK | TCP_PSH, peer.snd_nxt, n);
        peer.snd_nxt += n;
    }
}
static void peer_hear(const u8_t *raw, u32_t len) {
    const struct tcp_hdr *t = (const void *)(raw + 20);
    u32_t seq = lwip_ntohl(t->seqno), ack = lwip_ntohl(t->ackno), flags = TCPH_FLAGS(t), n = len - 20 - TCPH_HDRLEN_BYTES(t);
    if (flags & TCP_SYN) { peer.state = 1; peer.port = lwip_ntohs(t->dest); peer.ours = lwip_ntohs(t->src); peer.rcv = seq + 1; peer.iss = 1000; peer.rto = 1000;
        peer.snd_una = peer.snd_nxt = peer.end = 1001; peer_send(TCP_SYN | TCP_ACK, 1000, 0); return; }
    if (peer.state == 1) peer.state = 2;
    if (ack > peer.snd_una && ack <= peer.snd_nxt) {
        if (peer.timed && ack > peer.timed_seq) {
            u32_t m = now - peer.timed; peer.timed = 0;
            if (!peer.srtt) { peer.srtt = m + 1; peer.var = m / 2; } else { peer.var = (3 * peer.var + abs((int)(peer.srtt - m))) / 4; peer.srtt = (7 * peer.srtt + m) / 8; }
        }
        if (peer.srtt) peer.rto = peer.srtt + LWIP_MAX(200, 4 * peer.var);
        peer.snd_una = ack; peer.dup = 0;
        peer.timer = ack < peer.snd_nxt ? now + peer.rto : 0;
        if (ack < peer.recover) { peer_again++; peer_send(TCP_ACK, ack, LWIP_MIN(1400, peer.end - ack)); }
    } else if (!n && ack == peer.snd_una && peer.snd_nxt > ack && ++peer.dup == 3 && ack >= peer.recover) {
        peer.recover = peer.snd_nxt; peer.timed = 0; peer_again++; peer_send(TCP_ACK, ack, LWIP_MIN(1400, peer.end - ack));
    }
    if (n) {
        s32_t at = (s32_t)(seq - peer.rcv);
        for (u32_t i = 0; i < n; i++) if (at + (s32_t)i >= 0 && at + i < sizeof peer.have) peer.have[at + i] = 1;
        u32_t in = 0;
        while (in < sizeof peer.have && peer.have[in]) in++;
        memmove(peer.have, peer.have + in, sizeof peer.have - in);
        memset(peer.have + sizeof peer.have - in, 0, in);
        peer.rcv += in; came += in;
        if (peer_echo && in) peer.end += in; // the game's answer to what it heard
        if (!in || ++peer.held >= 2) peer_send(TCP_ACK, peer.snd_nxt, 0); else if (!peer.ack_at) peer.ack_at = now + 40;
    }
    peer_go();
}
static void peer_time(void) {
    if (peer.ack_at && now >= peer.ack_at) peer_send(TCP_ACK, peer.snd_nxt, 0);
    if (peer.timer && now >= peer.timer && peer.snd_una < peer.snd_nxt) {
        peer.timed = 0; peer.rto = LWIP_MIN(peer.rto * 2, 120000); peer.timer = now + peer.rto; peer.recover = peer.snd_nxt; peer.dup = 0;
        peer_again++; peer_send(TCP_ACK, peer.snd_una, LWIP_MIN(1400, peer.snd_nxt - peer.snd_una));
    }
}

// ---- the console's program ----
static struct tcp_pcb *pcb;
static int up, broken;
static u32_t got;
static err_t on_up(void *a, struct tcp_pcb *p, err_t e) { (void)a; (void)p; (void)e; up = 1; return ERR_OK; }
static void on_err(void *a, err_t e) { (void)a; (void)e; broken = 1; pcb = NULL; }
static err_t on_data(void *a, struct tcp_pcb *p, struct pbuf *b, err_t e) { (void)a; (void)e; if (!b) return ERR_OK; got += b->tot_len; tcp_recved(p, b->tot_len); pbuf_free(b); return ERR_OK; }
static err_t netif_up(struct netif *n) { n->output = output; n->mtu = 1500; n->name[0] = 's'; return ERR_OK; }
static int order(const void *a, const void *b) { return *(const u32_t *)a < *(const u32_t *)b ? -1 : 1; }

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    for (u32_t i = 0; i < LWIP_ARRAYSIZE(links); i++) if (!strcmp(links[i].name, argv[2])) k = &links[i];
    if (!k) return 2;
    srand(atoi(argv[3]));
    int game = !strcmp(argv[1], "game"), sending = !strcmp(argv[1], "up");
    struct netif n; ip4_addr_t me, mask, peer_at;
    IP4_ADDR(&me, 10, 0, 0, 1); IP4_ADDR(&mask, 255, 255, 255, 0); IP4_ADDR(&peer_at, 10, 0, 0, 2);
    lwip_init();
    netif_add(&n, &me, &mask, &peer_at, NULL, netif_up, ip_input);
    netif_set_default(&n); netif_set_up(&n); netif_set_link_up(&n);
    now = 100;
    peer_echo = game;
    pcb = tcp_new();
    tcp_err(pcb, on_err); tcp_recv(pcb, on_data);
    ip_addr_t there; ip_addr_copy_from_ip4(there, peer_at);
    tcp_connect(pcb, &there, 7172, on_up);
    static u32_t asked_at[8192], asked_end[8192], took[8192];
    u32_t asks = 0, answers = 0, next = 0, total = 0, size = k->speed ? 200000 : k->delay < 50 && k->loss < .02 ? 3000000 : 300000, limit = game ? 120000 : 600000, end = 0;
    for (; now < limit && !broken; now++) {
        for (int w = 0; w < 2; w++)
            while (way[w] && way[w]->at <= now) {
                Packet *p = way[w]; way[w] = p->next;
                if (w == 0) peer_hear(p->data, p->len);
                else {
                    struct pbuf *b = pbuf_alloc(PBUF_RAW, p->len, PBUF_RAM);
                    pbuf_take(b, p->data, p->len);
                    if (n.input(b, &n) != ERR_OK) pbuf_free(b);
                }
                free(p);
            }
        peer_time();
        sys_check_timeouts();
        if (!up || !pcb) continue;
        if (game && now >= next && now < limit - 15000) { // a step, a ping
            u32_t len = asks % 5 == 4 ? 30 : 14;
            if (tcp_write(pcb, text, len, 0) == ERR_OK) { total += len; asked_at[asks] = now; asked_end[asks++] = total; tcp_output(pcb); }
            next = now + 150 + rand() % 200;
        }
        while (game && answers < asks && got >= asked_end[answers]) { took[answers] = now - asked_at[answers]; answers++; }
        if (sending) {
            while (total < size && tcp_sndbuf(pcb) >= 1460 && tcp_write(pcb, text + total, LWIP_MIN(1460, size - total), 0) == ERR_OK) total += LWIP_MIN(1460, size - total);
            tcp_output(pcb);
            if (came >= size) { end = now; break; }
        } else if (!game) {
            if (!peer.state) continue;
            if (peer.end == 1001) { peer.end += size; tcp_write(pcb, text, 1, 0); tcp_output(pcb); }
            if (got >= size) { end = now; break; }
        }
    }
    if (game) {
        u32_t late = 0, worse = 0;
        for (u32_t i = answers; i < asks; i++) took[i] = now - asked_at[i];
        qsort(took, asks, 4, order);
        for (u32_t i = 0; i < asks; i++) { late += took[i] >= 600; worse += took[i] >= 1500; }
        printf("%u %u %u %u %u %u %u %u %d\n", took[asks / 2], took[asks * 99 / 100], took[asks - 1], late * 1000 / asks, sent_packets, again_bytes, needless_packets, needless_bytes, broken);
    } else printf("%u %u %u %u %u %u %u %u %d\n", end ? end : 999999, 0, 0, 0, sent_packets, again_bytes, needless_packets, sending ? needless_bytes : peer_again * 1400, broken);
    return 0;
}