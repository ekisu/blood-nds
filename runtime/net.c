// Wi-Fi: the console's saved networks, TCP connections and HTTP. tls.c adds HTTPS.
#include <dswifi9.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
static bool gone; // DSWifi still says "connected", but nobody answers any more
static void watch_wifi(void) {
    if (!wifi_lost(&watch)) return;
    gone = true;
    net_frame = NULL;
    wifi_watch_end(&watch);
    Wifi_DisconnectAP();
}
static bool online(void) { return !gone && Wifi_CheckInit() && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED && Wifi_GetIP(); }

// DSWifi 2.1.0 starts lwIP's thread and then adds the network without lwIP's lock. When the thread
// runs before that is done, lwIP's own check stops the console, and it was so in most sign-ins of one game. So
// the thread waits here for the end of it. Look at wifi_lwip_init in DSWifi when BlocksDS changes.
static volatile bool lwip_ready;
int __real_wifi_lwip_init(void);
int __wrap_wifi_lwip_init(void) {
    int result = __real_wifi_lwip_init();
    lwip_ready = true;
    return result;
}
void __real_sys_mark_tcpip_thread(void);
void __wrap_sys_mark_tcpip_thread(void) {
    while (!lwip_ready) cothread_yield_irq(IRQ_VBLANK);
    __real_sys_mark_tcpip_thread();
}

// Tries the networks saved in the console's settings until one works or time runs out.
u32 nds_net_connect(u32 seconds) {
    if (!Wifi_CheckInit() && !Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) return 0;
    bool trying = gone = false;
    for (u32 frames = seconds * 60; frames; frames--) {
        if (online()) { keep_name_servers(); net_frame = watch_wifi; return 1; }
        if (!trying) { Wifi_AutoConnect(); trying = true; }
        else if (Wifi_AssocStatus() == ASSOCSTATUS_CANNOTCONNECT) {
            Wifi_DisconnectAP();
            for (int i = 0; i < 60; i++) cothread_yield_irq(IRQ_VBLANK);
            trying = false;
        }
        alive();
        cothread_yield_irq(IRQ_VBLANK);
    }
    return online();
}
u32 nds_net_online(void) { return online(); }
void nds_net_leave(void) {
    net_frame = NULL;
    wifi_watch_end(&watch);
    if (Wifi_CheckInit()) Wifi_DisconnectAP();
}
u32 nds_net_address(void) { return online() ? ntohl(Wifi_GetIP()) : 0; }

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
    bool there = l.fd >= 0 && connect(l.fd, found->ai_addr, found->ai_addrlen) == 0;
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

#define CONNECTIONS 7 // DSWifi has 8 sockets, and watching the network takes one
static struct { bool used; Link link; } links[CONNECTIONS + 1];
static int listener = -1;

static u32 keep(Link l) {
    if (l.fd < 0) return 0;
    for (u32 i = 1; i <= CONNECTIONS; i++)
        if (!links[i].used) { links[i].used = true; links[i].link = l; return i; }
    link_close(l);
    problem = "too many connections";
    return 0;
}
static Link link_of(u32 c) { return c >= 1 && c <= CONNECTIONS && links[c].used ? links[c].link : no_link; }

u32 nds_net_open(const char *host, u32 len, u32 port, u32 secure) {
    char name[128];
    problem = "the host's name is too long";
    if (len >= sizeof(name)) return 0;
    memcpy(name, host, len);
    name[len] = 0;
    return keep(dial(name, port, secure));
}
u32 nds_net_send(u32 c, const u8 *data, u32 len) { Link l = link_of(c); return l.fd >= 0 && link_send(l, data, len); }
// Bytes read, 0 when nothing has arrived, -1 when the other side closed.
s32 nds_net_receive(u32 c, u8 *out, u32 room) {
    Link l = link_of(c);
    int n = l.fd < 0 ? LINK_ENDED : link_receive(l, out, room);
    return n < 0 ? -1 : n;
}
void nds_net_close(u32 c) {
    Link l = link_of(c);
    if (l.fd < 0) return;
    link_close(l);
    links[c].used = false;
}
u32 nds_net_listen(u32 port) {
    if (listener >= 0) close(listener);
    if (!online()) return 0;
    struct sockaddr_in here = {.sin_family = AF_INET, .sin_port = htons(port)};
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener >= 0 && bind(listener, (struct sockaddr *)&here, sizeof(here)) == 0 && listen(listener, 4) == 0) return 1;
    if (listener >= 0) close(listener);
    listener = -1;
    return 0;
}
u32 nds_net_accept(void) {
    if (listener < 0 || !ready_to(listener, POLLIN, 0)) return 0;
    return keep((Link){.fd = accept(listener, NULL, NULL)});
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
