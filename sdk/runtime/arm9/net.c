// Wi-Fi: the console's saved networks, UDP, TCP connections and HTTP. tls.c adds HTTPS.
#include <dswifi9.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"
#include "wifi.h"

const char *problem = "";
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
static bool online(void) { return !gone && Wifi_CheckInit() && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED && Wifi_GetIP(); }

static void rest(void) { alive(); cothread_yield_irq(IRQ_VBLANK); }
// End what there is of a connection. DSWifi takes a moment for it, and takes the old one for the new
// until then. The address goes when it is really off; one that stays for ten seconds says nothing. It
// takes from the frames there are, and says whether it is off.
static bool let_go(const volatile bool *leave, u32 *frames) {
    Wifi_DisconnectAP();
    for (int i = 0; i < 60 || (Wifi_GetIP() && i < 600); i++) {
        if (!*frames || (leave && *leave)) return false;
        --*frames;
        rest();
    }
    return Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED;
}
#define NOWHERE 240 // frames without getting anywhere, after which a try is lost

// Tries the networks saved in the console's settings until one works or time runs out.
static u32 join(u32 seconds, const volatile bool *leave) {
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
u32 nds_net_address(void) { return online() ? ntohl(Wifi_GetIP()) : 0; }

// ---- nonblocking IPv4 datagrams ----

enum {
    UDP_WOULD_BLOCK = -1, UDP_TOO_LARGE = -2, UDP_INVALID = -3, UDP_IN_USE = -4,
    UDP_OFFLINE = -5, UDP_FAILED = -6, UDP_NO_BUFFERS = -7,
    UDP_MAX_DATA = 65507, UDP_SOURCE = 6
};

static int udp_error(int e) {
    if (e == EWOULDBLOCK || e == EAGAIN) return UDP_WOULD_BLOCK;
    if (e == EMSGSIZE) return UDP_TOO_LARGE;
    if (e == EBADF || e == ENOTSOCK || e == EINVAL || e == EDESTADDRREQ || e == EADDRNOTAVAIL) return UDP_INVALID;
    if (e == EADDRINUSE) return UDP_IN_USE;
    if (e == ENETDOWN || e == ENETUNREACH || e == ENETRESET || e == EHOSTUNREACH || e == EHOSTDOWN) return UDP_OFFLINE;
    if (e == ENOBUFS || e == ENOMEM || e == EMFILE || e == ENFILE) return UDP_NO_BUFFERS;
    return UDP_FAILED;
}

// DSWifi uses fds 3..10 (3..30 with nix/dswifi.patch). Only accept sockets opened here:
// a stale fd may now belong to a TCP connection or the Wi-Fi watch.
static u32 udp_fds;
static bool udp_open(int fd) { return (u32)fd < 32 && (udp_fds & (1u << fd)); }

int nds_udp_socket(void) {
    if (!online()) return UDP_OFFLINE;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return udp_error(errno);
    int on = 1;
    if (fd >= 32 || ioctl(fd, FIONBIO, (char *)&on) != 0) {
        int error = fd >= 32 ? UDP_NO_BUFFERS : udp_error(errno);
        close(fd);
        return error;
    }
    udp_fds |= 1u << fd;
    return fd;
}

static struct sockaddr_in udp_address(u32 ip, u32 port) {
    return (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(ip), .sin_port = htons(port)};
}

int nds_udp_bind(int fd, u32 ip, u32 port) {
    if (!udp_open(fd) || port > 65535) return UDP_INVALID;
    if (!online()) return UDP_OFFLINE;
    struct sockaddr_in here = udp_address(ip, port);
    return bind(fd, (struct sockaddr *)&here, sizeof(here)) == 0 ? 0 : udp_error(errno);
}

int nds_udp_local_port(int fd) {
    if (!udp_open(fd)) return UDP_INVALID;
    struct sockaddr_in here;
    socklen_t size = sizeof(here);
    if (getsockname(fd, (struct sockaddr *)&here, &size) != 0) return udp_error(errno);
    if (size != sizeof(here) || here.sin_family != AF_INET) return UDP_FAILED;
    return ntohs(here.sin_port);
}

int nds_udp_send_to(int fd, u32 ip, u32 port, const u8 *data, u32 len) {
    if (!udp_open(fd) || !ip || !port || port > 65535 || (!data && len)) return UDP_INVALID;
    if (len > UDP_MAX_DATA) return UDP_TOO_LARGE;
    if (!online()) return UDP_OFFLINE;
    struct sockaddr_in to = udp_address(ip, port);
    // An empty slice may have a null pointer. Still send one datagram.
    const u8 empty = 0;
    int n = sendto(fd, len ? data : &empty, len, 0, (struct sockaddr *)&to, sizeof(to));
    if (n < 0) return udp_error(errno);
    return (u32)n == len ? n : UDP_FAILED;
}

int nds_udp_recv_from(int fd, u8 *out, u32 room) {
    if (!udp_open(fd) || !out || room <= UDP_SOURCE || room > UDP_MAX_DATA + 1 + UDP_SOURCE) return UDP_INVALID;
    if (!online()) return UDP_OFFLINE;
    // Blood reserves one extra payload byte to detect truncation, then six for the sender.
    u32 capacity = room - UDP_SOURCE;
    struct sockaddr_in from;
    socklen_t size = sizeof(from);
    int n = recvfrom(fd, out, capacity, 0, (struct sockaddr *)&from, &size);
    if (n < 0) return udp_error(errno);
    if (size != sizeof(from) || from.sin_family != AF_INET) return UDP_FAILED;
    memcpy(out + capacity, &from.sin_addr.s_addr, 4);
    memcpy(out + capacity + 4, &from.sin_port, 2);
    return n;
}

int nds_udp_close(int fd) {
    if (!udp_open(fd)) return UDP_INVALID;
    // Blood consumes the descriptor even if close reports an error.
    udp_fds &= ~(1u << fd);
    return close(fd) == 0 ? 0 : udp_error(errno);
}

bool ready_to(int fd, short what, int ms) {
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

// Left alone, lwIP asks a host that says nothing 13 times, once a second, and then gives up: nix/dswifi.patch.
#define CONNECT_MS 8000
// In short waits when there is `leave`, to notice that the program gave up. `wrong` says how it failed, or 0 when
// the time was over.
static bool reach(int fd, const struct addrinfo *to, u32 ms, const volatile bool *leave, int *wrong) {
    int on = 1, off = 0;
    *wrong = 0;
    socklen_t size = sizeof(*wrong);
    ioctl(fd, FIONBIO, (char *)&on);
    bool there = connect(fd, to->ai_addr, to->ai_addrlen) == 0;
    if (!there && errno == EINPROGRESS) {
        u64 end = nds_micros() + ms * 1000ull;
        while (!there && !(leave && *leave) && nds_micros() < end) there = ready_to(fd, POLLOUT, leave ? 100 : ms);
        there = there && getsockopt(fd, SOL_SOCKET, SO_ERROR, wrong, &size) == 0 && !*wrong;
    }
    ioctl(fd, FIONBIO, (char *)&off);
    return there;
}

// A TCP connection, through TLS when tls is set.
typedef struct { int fd; Tls *tls; } Link;
static const Link no_link = {.fd = -1};

static Link dial(const char *host, u32 port, bool secure) {
    char service[8];
    problem = "not connected to Wi-Fi";
    if (!online()) return no_link;
    snprintf(service, sizeof(service), "%lu", (unsigned long)port);
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *found;
    problem = "no such host";
    keep_name_servers();
    if (getaddrinfo(host, service, &hint, &found) != 0) return no_link;
    Link l = {.fd = socket(AF_INET, SOCK_STREAM, 0)};
    int wrong;
    bool there = l.fd >= 0 && reach(l.fd, found, CONNECT_MS, NULL, &wrong);
    freeaddrinfo(found);
    problem = there ? "" : "the host does not answer";
    if (there && secure) {
#ifdef NDS_HTTPS
        l.tls = tls_open(l.fd, host);
        there = l.tls != NULL;
#else
        problem = "HTTPS needs https = true in nds.toml";
        there = false;
#endif
    }
    if (there) return l;
    if (l.fd >= 0) close(l.fd);
    return no_link;
}

static bool link_send(Link l, const u8 *data, u32 len) {
#ifdef NDS_HTTPS
    if (l.tls) return tls_send(l.tls, data, len);
#endif
    while (len) {
        if (!ready_to(l.fd, POLLOUT, 10000)) return false;
        int n = send(l.fd, data, len, 0);
        if (n <= 0) return false;
        data += n;
        len -= n;
        alive();
    }
    return true;
}
// The bytes read, or a LINK_ value.
static int link_receive(Link l, u8 *out, u32 room) {
#ifdef NDS_HTTPS
    if (l.tls) return tls_receive(l.tls, out, room);
#endif
    if (!ready_to(l.fd, POLLIN, 0)) return LINK_EMPTY;
    int n = recv(l.fd, out, room, 0);
    return n > 0 ? n : n == 0 ? LINK_ENDED : LINK_CUT;
}
static void link_close(Link l) {
#ifdef NDS_HTTPS
    if (l.tls) tls_close(l.tls);
#endif
    shutdown(l.fd, SHUT_RDWR);
    close(l.fd);
}

// ---- connections: small numbers, 0 is none ----

// The SDK's DSWifi has 8 sockets, and watching the network takes one. nix/dswifi.nix has 28.
#if NDS_DSI
#define CONNECTIONS 19
#define LISTENERS 8
#else
#define CONNECTIONS 7
#define LISTENERS 4
#endif
// What a connection is busy with: a file on its way, or its own opening. why says what broke it.
typedef struct { volatile u32 state, moved; u32 at; int file; bool up, leave; u8 *room; const char *why; } Moving;
static struct { bool used; Link link; Moving moving; } links[CONNECTIONS + 1];
static struct { u32 port; int fd; } listeners[LISTENERS]; // port 0 is free
static volatile bool something; // a file or an opening ended since the last nds_net_wait

static u32 keep(Link l) {
    if (l.fd < 0) return 0;
    for (u32 i = 1; i <= CONNECTIONS; i++)
        if (!links[i].used) {
            links[i].used = true;
            links[i].link = l;
            links[i].moving = (Moving){0};
            return i;
        }
    link_close(l);
    problem = "too many connections";
    return 0;
}
static Link link_of(u32 c) { return c >= 1 && c <= CONNECTIONS && links[c].used && !links[c].moving.leave ? links[c].link : no_link; }

u32 nds_net_open(const char *host, u32 len, u32 port, u32 secure) {
    char name[128];
    problem = "the host's name is too long";
    if (len >= sizeof(name)) return 0;
    memcpy(name, host, len);
    name[len] = 0;
    return keep(dial(name, port, secure));
}
u32 nds_net_send(u32 c, const u8 *data, u32 len) { Link l = link_of(c); return l.fd >= 0 && link_send(l, data, len); }
// What the network takes now of data, without waiting: the bytes, or -1 when the connection is gone.
s32 nds_net_send_some(u32 c, const u8 *data, u32 len) {
    Link l = link_of(c);
    if (l.fd < 0) return -1;
#ifdef NDS_HTTPS
    if (l.tls) return tls_send(l.tls, data, len) ? (s32)len : -1;
#endif
    if (len == 0 || !ready_to(l.fd, POLLOUT, 0)) return 0;
    int n = send(l.fd, data, len, MSG_DONTWAIT);
    return n >= 0 ? n : errno == EWOULDBLOCK || errno == EAGAIN ? 0 : -1;
}
// Bytes read, 0 when nothing has arrived, -1 when the other side closed.
s32 nds_net_receive(u32 c, u8 *out, u32 room) {
    Link l = link_of(c);
    int n = l.fd < 0 ? LINK_ENDED : link_receive(l, out, room);
    return n < 0 ? -1 : n;
}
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
#define CALL_STACK (12 * 1024)
static int call_and_keep(void *of) {
    static u32 most;
    u32 *low = thread_paint(CALL_STACK);
    Call *call = of;
    u32 c = call->c;
    Moving *m = &links[c].moving;
    int fd = links[c].link.fd = call_host(call, m);
    free(call);
    if (m->leave) { if (fd >= 0) link_close(links[c].link); links[c].used = false; }
    thread_check("calling a host", low, CALL_STACK, &most);
    m->state = fd >= 0 ? MOVED : MOVE_BROKE;
    something = true;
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
    links[c].used = true;
    links[c].link = no_link;
    links[c].moving = (Moving){.state = MOVES};
    if (cothread_create(call_and_keep, call, CALL_STACK, COTHREAD_DETACHED) >= 0) { problem = ""; return c; }
    links[c].used = false;
    free(call);
    return 0;
}

void nds_net_close(u32 c) {
    if (c >= 1 && c <= CONNECTIONS && links[c].used && links[c].link.fd < 0) { // it did not open, or not yet
        if (links[c].moving.state == MOVES) links[c].moving.leave = true;
        else links[c].used = false;
        return;
    }
    Link l = link_of(c);
    if (l.fd < 0) return;
    if (links[c].moving.state == MOVES) { // its thread is using it, and closes it
        links[c].moving.leave = true;
        shutdown(l.fd, SHUT_RDWR);
        // At most a quarter of a second, so that the program can remove or read what it wrote
        while (links[c].moving.up && links[c].moving.state == MOVES) cothread_yield();
        return;
    }
    link_close(l);
    links[c].used = false;
}
// The address of the other side.
u32 nds_net_peer(u32 c) {
    struct sockaddr_in who;
    socklen_t size = sizeof(who);
    Link l = link_of(c);
    return l.fd >= 0 && getpeername(l.fd, (struct sockaddr *)&who, &size) == 0 ? ntohl(who.sin_addr.s_addr) : 0;
}
void nds_net_deafen(u32 port) {
    for (u32 i = 0; i < LISTENERS; i++)
        if (port && listeners[i].port == port) { close(listeners[i].fd); listeners[i].port = 0; }
}
u32 nds_net_listen(u32 port) {
    nds_net_deafen(port);
    if (!online() || port == 0) return 0;
    for (u32 i = 0; i < LISTENERS; i++) {
        if (listeners[i].port) continue;
        struct sockaddr_in here = {.sin_family = AF_INET, .sin_port = htons(port)};
        int on = 1, fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return 0;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        if (bind(fd, (struct sockaddr *)&here, sizeof(here)) || listen(fd, 4)) { close(fd); return 0; }
        listeners[i].port = port;
        listeners[i].fd = fd;
        return 1;
    }
    return 0;
}
// port 0 is any of them.
u32 nds_net_accept(u32 port) {
    for (u32 i = 0; i < LISTENERS; i++) {
        if (!listeners[i].port || (port && listeners[i].port != port) || !ready_to(listeners[i].fd, POLLIN, 0)) continue;
        Link l = {.fd = accept(listeners[i].fd, NULL, NULL)};
        int on = 1;
        if (l.fd >= 0) setsockopt(l.fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)); // answers leave at once
        return keep(l);
    }
    return 0;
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
    u32 end = m->up ? travel_in(m, links[c].link.fd) : travel_out(m, links[c].link.fd);
    // The file is safe on the card only when closing it worked.
    if (close(m->file) != 0 && m->up) end = MOVE_FULL;
    if (end == MOVE_FULL) m->why = CARD_FULL;
    free(m->room);
    if (m->leave) { link_close(links[c].link); links[c].used = false; }
    thread_check(m->up ? "a file coming in" : "a file going out", low, THREAD_STACK, &most);
    m->state = end;
    something = true;
    return 0;
}

// how: 0 sends the file from byte `from` on; 1 writes a new one; 2 writes from byte `from` on and
// drops what the file had after it; 3 adds to its end.
u32 nds_net_travel(u32 c, const char *path, u32 len, u32 from, u32 how) {
    static const int ways[] = {O_RDONLY, O_WRONLY | O_CREAT | O_TRUNC, O_WRONLY | O_CREAT, O_WRONLY | O_CREAT};
    Link l = link_of(c);
    problem = "no such connection, or it is busy";
    if (l.fd < 0 || how > 3 || links[c].moving.state == MOVES) return 0;
    problem = "files do not travel through TLS";
    if (l.tls) return 0;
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
        struct pollfd p[CONNECTIONS + LISTENERS];
        u32 n = 0;
        for (u32 i = 1; i <= CONNECTIONS; i++)
            if (links[i].used && links[i].link.fd >= 0 && links[i].moving.state != MOVES) p[n++] = (struct pollfd){.fd = links[i].link.fd, .events = POLLIN};
        for (u32 i = 0; i < LISTENERS; i++)
            if (listeners[i].port) p[n++] = (struct pollfd){.fd = listeners[i].fd, .events = POLLIN};
        if (n && poll(p, n, 0) > 0) return 1;
        for (u64 end = nds_micros() + 500; nds_micros() < end;) {
            // A little before the picture ends: a program that is late for it, because another thread works, waits a whole one
            if ((REG_VCOUNT >= 150 && REG_VCOUNT < 192) || frame_count() != frame) { rested = frame_count(); return 0; }
            cothread_yield();
        }
    }
}
// ---- HTTP/1.0, so the answer is never chunked ----

static u8 *answer;
static u32 answer_len, body_at;

// The Content-Length header of the answer, or -1.
static s32 promised(const char *head, const char *end) {
    while ((head = memchr(head, '\n', end - head)) && ++head < end)
        if (!strncasecmp(head, "Content-Length:", 15)) return atoi(head + 15);
    return -1;
}

// headers are whole lines, each with its \r\n, or nothing when nds.Net refused them.
// Returns the status, or 0 when there is no whole answer.
u32 nds_http(const char *url, u32 url_len, const u8 *headers, u32 headers_len, const u8 *body, u32 body_len, u32 post) {
    char host[128], head[640];
    free(answer);
    answer = NULL;
    answer_len = body_at = 0;
    problem = "a header has a line break, no name, or a name the console fills in";
    if (!headers_len) return 0;
    problem = "not an http:// or https:// address of up to 400 bytes";
    if (url_len < 8 || url_len > 400) return 0;
    for (u32 i = 0; i < url_len; i++) if (url[i] <= ' ' || url[i] == 127) return 0; // a new line would add headers
    bool secure = !strncasecmp(url, "https://", 8);
    if (!secure && strncasecmp(url, "http://", 7)) return 0;
    const char *at = url + 7 + secure, *end = url + url_len, *slash = memchr(at, '/', end - at);
    if (!slash) slash = end;
    const char *colon = memchr(at, ':', slash - at);
    u32 host_len = (colon ? colon : slash) - at, port = colon ? 0 : secure ? 443 : 80;
    if (host_len == 0 || host_len >= sizeof(host)) return 0;
    if (colon) for (const char *c = colon + 1; c < slash && *c >= '0' && *c <= '9'; c++) port = port * 10 + *c - '0';
    memcpy(host, at, host_len);
    host[host_len] = 0;
    int n = snprintf(head, sizeof(head), "%s %.*s HTTP/1.0\r\nHost: %.*s\r\nConnection: close\r\n",
                     post ? "POST" : "GET", slash < end ? (int)(end - slash) : 1, slash < end ? slash : "/", (int)(slash - at), at);
    if (post) n += snprintf(head + n, sizeof(head) - n, "Content-Length: %lu\r\n", (unsigned long)body_len);
    Link l = dial(host, port, secure);
    if (l.fd < 0) return 0;
    u32 room = 0;
    int got = LINK_CUT;
    problem = "the connection broke";
    bool ok = link_send(l, (const u8 *)head, n) && link_send(l, headers, headers_len) &&
              link_send(l, (const u8 *)"\r\n", 2) && (!post || link_send(l, body, body_len));
    while (ok) {
        if (answer_len + 1 >= room) {
            room = room ? room * 2 : 8192;
            u8 *more = realloc(answer, room);
            if (!more) { problem = "out of memory: the answer is too long"; ok = false; break; }
            answer = more;
        }
        got = link_receive(l, answer + answer_len, room - answer_len - 1);
        if (got == LINK_EMPTY) {
            if (!ready_to(l.fd, POLLIN, 15000)) { problem = "no answer in time"; ok = false; }
            continue;
        }
        if (got < 0) break;
        answer_len += got;
        alive();
    }
    link_close(l);
    if (!ok || !answer) return 0;
    answer[answer_len] = 0;
    char *blank = strstr((char *)answer, "\r\n\r\n");
    unsigned status = 0;
    if (!blank || sscanf((char *)answer, "HTTP/%*s %u", &status) != 1) { problem = "the answer is not HTTP"; return 0; }
    // A connection that breaks may have lost the end, unless the answer said how long it is.
    s32 want = promised((char *)answer, blank + 2);
    if (want >= 0 ? answer_len - (blank + 4 - (char *)answer) < (u32)want : got == LINK_CUT) { problem = "the answer was cut short"; return 0; }
    problem = "";
    body_at = blank + 4 - (char *)answer;
    return status;
}
u32 nds_http_size(void) { return answer_len - body_at; }
u32 nds_http_body(u8 *out, u32 room) {
    u32 n = answer_len - body_at;
    if (n > room) n = room;
    if (n) memcpy(out, answer + body_at, n);
    free(answer);
    answer = NULL;
    answer_len = body_at = 0;
    return n;
}
