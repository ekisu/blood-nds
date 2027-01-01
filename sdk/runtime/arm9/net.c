// Wi-Fi, DNS, standard sockets and background transfers.
#include <dswifi9.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"
#include "wifi.h"

#ifndef NDS_HTTPS
// Remain linkable without bringing Mbed TLS into ordinary games.
u32 nds_random_bytes(u8 *out, u32 room) {
    if (room) memset(out, 0, room);
    return 0;
}
int32_t nds_root_der(u32 index, u8 *out, u32 room) { return 0; }
#endif

static const char *problem = ""; // last transfer error
u32 nds_net_problem(char *out, u32 room) {
    u32 n = strlen(problem);
    if (n > room) n = room;
    memcpy(out, problem, n);
    return n;
}

static void keep_name_servers(void);
static WifiWatch watch;
static bool gone; // what DSWifi may still call "connected" is over: nobody answers, or the program left
static void watch_wifi(void) {
    // The router probe is IPv4-only. On a v6-only link, follow association
    // and address lifetime instead of declaring the radio lost every frame.
    if (!Wifi_GetIP() && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED && Wifi_GetIPv6(NULL)) {
        if (watch.open) wifi_watch_end(&watch);
        return;
    }
    // The time to miss an answer is the console's: a program busy with news shows few pictures
    static u32 seen;
    u32 now = frame_count(), passed = now - seen;
    seen = now;
    if (passed > 8) passed = 8; // it did not look for a while, so nor did it hear what was answered
    while (passed && !wifi_lost(&watch)) passed--;
    if (!passed) return;
    gone = true;
    net_frame = NULL;
    wifi_watch_end(&watch);
    Wifi_DisconnectAP();
}
static bool online(void) {
    return !gone && Wifi_CheckInit() && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED && (Wifi_GetIP() || Wifi_GetIPv6(NULL));
}

static void rest(void) { alive(); cothread_yield_irq(IRQ_VBLANK); }
// End what there is of a connection. DSWifi takes a moment for it, and takes the old one for the new
// until then. The address goes when it is really off; one that stays for ten seconds says nothing. It
// takes from the frames there are, and says whether it is off.
static bool let_go(const volatile bool *leave, u32 *frames) {
    Wifi_DisconnectAP();
    for (int i = 0; i < 60 || ((Wifi_GetIP() || Wifi_GetIPv6(NULL)) && i < 600); i++) {
        if (!*frames || (leave && *leave)) return false;
        --*frames;
        rest();
    }
    return Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED;
}
#define NOWHERE 240 // frames without getting anywhere, after which a try is lost

// Tries the networks saved in the console's settings until one works or time runs out.
static u32 join(u32 seconds, const volatile bool *leave) {
#ifdef NDS_ARM7
    if (!nds7_has(NDS7_WIFI)) return 0;
#endif
    if (!Wifi_CheckInit() && !Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) return 0;
    u32 frames = seconds * 60, lost = 0;
    if (!online()) {
        net_frame = NULL; // nobody watches a network that is not there
        wifi_watch_end(&watch);
        while (gone) {
            if (let_go(leave, &frames)) gone = false;
            else if (!frames || (leave && *leave)) return 0;
        }
    }
    bool trying = false;
    while (!(leave && *leave)) {
        if (online()) { keep_name_servers(); net_frame = watch_wifi; return 1; }
        if (!frames) break;
        int now = Wifi_AssocStatus();
        // The router did not take the console: DSWifi says so for a moment in every try, but then for good
        lost = trying && now == ASSOCSTATUS_DISCONNECTED ? lost + 1 : 0;
        if (!trying) { Wifi_AutoConnect(); trying = true; }
        else if (now == ASSOCSTATUS_CANNOTCONNECT || lost > NOWHERE) {
            if (!let_go(leave, &frames)) break;
            trying = false;
            lost = 0;
            continue;
        }
        rest();
        frames--;
    }
    // The next time should not find half a connection: it waits until this one is off
    gone = true;
    Wifi_DisconnectAP();
    return 0;
}
// The same while the program goes on: a thread tries.
static struct { volatile bool on, leave; u32 seconds; } joining;
#define JOIN_STACK (16 * 1024)
static int join_on(void *of) {
    (void)of;
    static u32 most;
    u32 *low = thread_paint(JOIN_STACK);
    join(joining.seconds, &joining.leave);
    thread_check("joining Wi-Fi", low, JOIN_STACK, &most);
    joining.on = false;
    return 0;
}
void nds_net_join(u32 seconds) {
#ifdef NDS_ARM7
    if (!nds7_has(NDS7_WIFI)) return;
#endif
    if (joining.on || online()) return;
    joining.on = true;
    joining.leave = false;
    joining.seconds = seconds;
    if (cothread_create(join_on, NULL, JOIN_STACK, COTHREAD_DETACHED) < 0) joining.on = false;
}
u32 nds_net_joining(void) { return joining.on; }
static void stop_joining(void) {
    joining.leave = true;
    while (joining.on) cothread_yield();
}
u32 nds_net_connect(u32 seconds) {
    stop_joining();
    return join(seconds, NULL);
}
u32 nds_net_online(void) { return online(); }
void nds_net_leave(void) {
    stop_joining();
    net_frame = NULL;
    wifi_watch_end(&watch);
    if (!Wifi_CheckInit()) return;
    gone = true; // DSWifi goes on for a moment, and that is not the next connection
    Wifi_DisconnectAP();
}
u64 nds_net_ipv4(void) {
    if (!online()) return 0;
    struct in_addr gateway, mask = {0}, dns[2];
    struct in_addr ip = Wifi_GetIPInfo(&gateway, &mask, &dns[0], &dns[1]);
    if (!ip.s_addr || ip.s_addr == INADDR_NONE) return 0;
    return ((u64)ntohl(ip.s_addr) << 32) | ntohl(mask.s_addr);
}

// DSWifi has no call that tells which access point is in use. This is how its private Wifi_MainStruct
// begins, in the SDK's build and in nix/dswifi.nix. tests/loose compares it with DSWifi's source.
typedef struct {
    u8 modes[6];
    u32 flags7;
    u16 reqFlags;
    u32 counter7;
    u16 mac[3];
    u8 library_modes[2];
    Wifi_AccessPoint ap;
} WifiHead;
extern const volatile WifiHead *WifiData;

// 0 when offline, 1 for a DS's radio and 2 for a DSi's. out takes the channel, the signal, the packets
// received, lost, sent and refused, and the disconnections. See wifi_link in hardware.blood.
u32 nds_net_link(u32 *out, u32 room) {
    if (room < 7 || !online()) return 0;
    bool dsi = NDS_DSI && isDSiMode();
    out[0] = WifiData->ap.channel;
    // The signal DSWifi keeps apart is the last network's until a beacon of this one comes. The list of
    // access points has the address beside each signal.
    out[1] = 0;
    int heard = Wifi_GetNumAP();
    for (int i = 0; i < heard; i++) {
        Wifi_AccessPoint ap;
        if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK) continue;
        int same = 0;
        while (same < 6 && ap.bssid[same] == WifiData->ap.bssid[same]) same++;
        if (same < 6) continue;
        if (ap.rssi) out[1] = ap.rssi + 65536;
        break;
    }
    out[2] = Wifi_GetStats(WSTAT_RXQUEUEDPACKETS);
    out[3] = Wifi_GetStats(WSTAT_RXQUEUEDLOST);
    out[4] = Wifi_GetStats(WSTAT_TXQUEUEDPACKETS);
    out[5] = Wifi_GetStats(WSTAT_TXQUEUEDREJECTED);
    out[6] = dsi ? Wifi_GetStats(WSTAT_HW_1B1) : 0; // nix/dswifi.patch counts here. On a DS it is a hardware register
    return dsi ? 2 : 1;
}

// Standard Blood sockets and transfers each own their descriptors.
static bool sock_online(void) { return online(); }
#include "sockets.h"

static bool ready_to(int fd, short what, int ms) {
    struct pollfd p = {.fd = fd, .events = what};
    return poll(&p, 1, ms) > 0;
}

// Routers with IPv6 announce a name server of their own every so often, and DSWifi's lwIP puts it
// over the ones the network gave, where it does not answer: each new name then takes 7 seconds.
// So keep the IPv4 servers and put them back before a lookup. lwIP's address type is not in the
// SDK's headers: check this against lwip/ip_addr.h when BlocksDS changes.
typedef struct { u32 address[4]; u8 type; } Server; // type 0 is IPv4, 6 is IPv6
const Server *dns_getserver(u8 index);
void dns_setserver(u8 index, const Server *server);

static void keep_name_servers(void) {
    static Server kept[2];
    for (int i = 0; i < 2; i++) {
        const Server *now = dns_getserver(i);
        if (now->type == 0 && now->address[0]) kept[i] = *now;
        else if (kept[i].address[0]) dns_setserver(i, &kept[i]);
    }
}

#include "dns.h"

// Poll in short waits so the worker can notice cancellation. A timeout leaves *wrong at zero.
static bool reach(int fd, const struct addrinfo *to, u32 ms, const volatile bool *leave, int *wrong) {
    int on = 1, off = 0;
    *wrong = 0;
    socklen_t size = sizeof(*wrong);
    ioctl(fd, FIONBIO, (char *)&on);
    bool there = connect(fd, to->ai_addr, to->ai_addrlen) == 0;
    if (!there && errno == EINPROGRESS) {
        u64 end = nds_micros() + ms * 1000ull;
        while (!there && !*leave && nds_micros() < end) there = ready_to(fd, POLLOUT, 100);
        there = there && getsockopt(fd, SOL_SOCKET, SO_ERROR, wrong, &size) == 0 && !*wrong;
    }
    ioctl(fd, FIONBIO, (char *)&off);
    return there;
}

static void close_stream(int fd) {
    shutdown(fd, SHUT_RDWR);
    close(fd);
}

// ---- background transfers: small numbers, 0 is none ----

// The SDK's DSWifi has 8 sockets, and watching the network takes one. nix/dswifi.nix has 28.
#if NDS_DSI
#define CONNECTIONS 19
#else
#define CONNECTIONS 7
#endif
// What a connection is busy with: a file on its way, or its own opening. why says what broke it.
typedef struct { volatile u32 state, moved; u32 at; int file; bool up, leave; u8 *room; const char *why; } Moving;
#include "transfer_socket.h"
static volatile bool something; // a file or an opening ended since the last nds_net_wait

// ---- opening while the program goes on: a thread waits for the host ----

typedef struct { u32 c, port, seconds; char host[128]; } Call;

// The socket, or -1 with the reason in m->why. A host that says nothing is asked again until the time is over, also
// after lwIP gave up on it. One that refuses is not.
static int call_host(const Call *call, Moving *m) {
    char service[8];
    snprintf(service, sizeof(service), "%lu", (unsigned long)call->port);
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *found;
    m->why = "no such host";
    keep_name_servers();
    if (getaddrinfo(call->host, service, &hint, &found) != 0) return -1;
    int on = 1, fd, wrong;
    u64 now = nds_micros(), end = now + call->seconds * 1000000ull;
    do {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        m->why = fd < 0 ? "too many connections" : "the host does not answer";
        if (fd < 0) break;
        if (reach(fd, found, (end - now) / 1000, &m->leave, &wrong)) {
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
            break;
        }
        close(fd);
        fd = -1;
        cothread_yield_irq(IRQ_VBLANK); // a network that is gone fails at once
        now = nds_micros();
    } while (wrong == ECONNABORTED && !m->leave && now < end);
    freeaddrinfo(found);
    return fd;
}
// Publish the descriptor and the terminal state together. A cancelled worker
// must not touch its slot again after making it available to attach_socket.
static void finish_move(u32 c, int fd, u32 state) {
    int old = enterCriticalSection();
    bool cancelled = links[c].moving.leave;
    if (!cancelled) {
        links[c].fd = fd;
        links[c].moving.state = state;
        something = true;
    }
    leaveCriticalSection(old);
    if (cancelled) {
        if (fd >= 0) close_stream(fd);
        old = enterCriticalSection();
        links[c].moving.state = state;
        links[c].used = false;
        something = true;
        leaveCriticalSection(old);
    }
}
#define CALL_STACK (12 * 1024)
static int call_and_keep(void *of) {
    static u32 most;
    u32 *low = thread_paint(CALL_STACK);
    Call *call = of;
    u32 c = call->c;
    Moving *m = &links[c].moving;
    int fd = call_host(call, m);
    free(call);
    thread_check("calling a host", low, CALL_STACK, &most);
    finish_move(c, fd, fd >= 0 ? MOVED : MOVE_BROKE);
    return 0;
}
u32 nds_net_open_soon(const char *host, u32 len, u32 port, u32 seconds) {
    problem = "not connected to Wi-Fi";
    if (!online()) return 0;
    problem = "the host's name is too long";
    if (len >= sizeof(((Call *)0)->host)) return 0;
    u32 c = 1;
    while (c <= CONNECTIONS && links[c].used) c++;
    problem = "too many connections";
    if (c > CONNECTIONS) return 0;
    problem = "out of memory";
    Call *call = malloc(sizeof(Call));
    if (!call) return 0;
    *call = (Call){.c = c, .port = port, .seconds = seconds};
    memcpy(call->host, host, len);
    call->host[len] = 0;
    links[c] = (TransferSlot){.used = true, .family = 4, .fd = -1, .moving.state = MOVES};
    if (cothread_create(call_and_keep, call, CALL_STACK, COTHREAD_DETACHED) >= 0) { problem = ""; return c; }
    links[c].used = false;
    free(call);
    return 0;
}

void nds_net_close(u32 c) {
    if (!c || c > CONNECTIONS || !links[c].used || links[c].moving.leave) return;
    Moving *m = &links[c].moving;
    // Wake a file worker before giving it ownership of close. It may finish
    // during shutdown; never call lwIP with interrupts disabled.
    if (m->state == MOVES && links[c].fd >= 0) shutdown(links[c].fd, SHUT_RDWR);
    int old = enterCriticalSection();
    bool busy = m->state == MOVES;
    if (busy) m->leave = true;
    leaveCriticalSection(old);
    if (busy) {
        // Don't let the caller remove or read the file until the last write.
        while (m->up && m->state == MOVES) cothread_yield();
        return;
    }
    if (links[c].fd >= 0) close_stream(links[c].fd);
    links[c].used = false;
}
// ---- files that travel by themselves: each has a thread, so the program goes on ----

#define TRAVEL (64 * 1024) // what one read or write of the card moves; whole and at round places is its fastest
#define TRAVEL_WAIT 30000  // how long the other side may say nothing

// Each gives the state the file ends in, and says why when it broke.
static u32 travel_out(Moving *m, int fd) {
    while (!m->leave) {
        int n = read(m->file, m->room, TRAVEL - (m->at & (TRAVEL - 1)));
        if (n == 0) return MOVED;
        if (n < 0) { m->why = "the file cannot be read"; return MOVE_BROKE; }
        for (int sent = 0; sent < n && !m->leave;) {
            int k = send(fd, m->room + sent, n - sent, 0);
            if (k <= 0) { m->why = "the connection broke"; return MOVE_BROKE; }
            sent += k;
            m->moved += k;
        }
        m->at += n;
    }
    return MOVE_BROKE;
}
static u32 travel_in(Moving *m, int fd) {
    u32 quiet = 0;
    while (!m->leave) {
        u32 have = 0, room = TRAVEL - (m->at & (TRAVEL - 1));
        int n = 1;
        while (have < room && !m->leave) {
            n = recv(fd, m->room + have, room - have, MSG_DONTWAIT);
            if (n < 0 && errno == EWOULDBLOCK) {
                // In short waits, to notice that the program closed the connection
                if (!ready_to(fd, POLLIN, 250) && (quiet += 250) >= TRAVEL_WAIT) break;
                continue;
            }
            if (n <= 0) break;
            quiet = 0;
            have += n;
            m->moved += n;
        }
        if (have && write(m->file, m->room, have) != (int)have) return MOVE_FULL;
        m->at += have;
        if (n == 0) return MOVED;
        if (n < 0) { m->why = "the connection broke"; return MOVE_BROKE; }
    }
    return MOVE_BROKE;
}
#define THREAD_STACK (12 * 1024)
static int travel(void *of) {
    static u32 most;
    u32 *low = thread_paint(THREAD_STACK);
    u32 c = (u32)of;
    Moving *m = &links[c].moving;
    u32 end = m->up ? travel_in(m, links[c].fd) : travel_out(m, links[c].fd);
    // The file is safe on the card only when closing it worked.
    if (close(m->file) != 0 && m->up) end = MOVE_FULL;
    if (end == MOVE_FULL) m->why = CARD_FULL;
    free(m->room);
    thread_check(m->up ? "a file coming in" : "a file going out", low, THREAD_STACK, &most);
    finish_move(c, links[c].fd, end);
    return 0;
}

// how: 0 sends the file from byte `from` on; 1 writes a new one; 2 writes from byte `from` on and
// drops what the file had after it; 3 adds to its end.
u32 nds_net_travel(u32 c, const char *path, u32 len, u32 from, u32 how) {
    static const int ways[] = {O_RDONLY, O_WRONLY | O_CREAT | O_TRUNC, O_WRONLY | O_CREAT, O_WRONLY | O_CREAT};
    problem = "no such connection, or it is busy";
    if (how > 3 || idle_fd(c) < 0) return 0;
    Moving *m = &links[c].moving;
    *m = (Moving){.up = how > 0, .file = file_open(path, len, ways[how])};
    problem = "cannot open the file";
    if (m->file < 0) return 0;
    if (how != 1) {
        u32 end = file_seek(m->file, 0, SEEK_END);
        if (how == 3) from = end;
        bool good = end >= from && file_seek(m->file, from, SEEK_SET) == from;
        if (how == 2) good = good && ftruncate(m->file, from) == 0;
        if (!good) { problem = "the file is not that long"; close(m->file); return 0; }
        m->at = from;
    }
    problem = "out of memory";
    m->room = memalign(32, TRAVEL);
    m->state = MOVES;
    if (m->room && cothread_create(travel, (void *)c, THREAD_STACK, COTHREAD_DETACHED) >= 0) { problem = ""; return 1; }
    free(m->room);
    close(m->file);
    m->state = 0;
    return 0;
}
// 0 when nothing was asked, or one of the MOVES in runtime.h. out takes the bytes so far.
u32 nds_net_travelled(u32 c, u32 *out, u32 room) {
    if (c < 1 || c > CONNECTIONS || !links[c].used || links[c].moving.leave || room < 1) return 0;
    const Moving *m = &links[c].moving;
    out[0] = m->moved;
    if (m->state == MOVE_BROKE || m->state == MOVE_FULL) problem = m->why;
    return m->state;
}

// Rests until something happens on the network or the picture is about to end. True for the network.
u32 nds_net_wait(void) {
    static u32 rested; // the frame that last had its turn
    u32 frame = frame_count();
    // Something the program leaves unread would be news forever, and no picture would ever show
    if (frame - rested > 4) { rested = frame; return 0; }
    while (1) {
        if (something) { something = false; return 1; }
        struct pollfd p[CONNECTIONS + SOCK_FDS];
        u32 n = 0;
        for (u32 i = 1; i <= CONNECTIONS; i++) {
            int fd = idle_fd(i);
            if (fd >= 0) p[n++] = (struct pollfd){.fd = fd, .events = POLLIN};
        }
        // Preserve the combined wait for TCP listeners, data and completed
        // transfers. Use std.sys.Poll for a subset or to tell the events apart.
        for (int fd = 0; fd < SOCK_FDS; fd++)
            if (sock_fds[fd].stream) p[n++] = (struct pollfd){.fd = fd, .events = POLLIN};
        if (n && poll(p, n, 0) > 0) return 1;
        for (u64 end = nds_micros() + 500; nds_micros() < end;) {
            // A little before the picture ends: a program that is late for it, because another thread works, waits a whole one
            if ((REG_VCOUNT >= 150 && REG_VCOUNT < 192) || frame_count() != frame) { rested = frame_count(); return 0; }
            cothread_yield();
        }
    }
}
