// Wi-Fi: the console's saved networks, TCP connections and plain HTTP.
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

#include "runtime.h"

static bool online(void) { return Wifi_CheckInit() && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED && Wifi_GetIP(); }

// Tries the networks saved in the console's settings until one works or time runs out.
u32 nds_net_connect(u32 seconds) {
    if (!Wifi_CheckInit() && !Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) return 0;
    bool trying = false;
    for (u32 frames = seconds * 60; frames; frames--) {
        if (online()) return 1;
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
void nds_net_leave(void) { if (Wifi_CheckInit()) Wifi_DisconnectAP(); }
u32 nds_net_address(void) { return online() ? ntohl(Wifi_GetIP()) : 0; }

static bool ready_to(int fd, short what, int ms) {
    struct pollfd p = {.fd = fd, .events = what};
    return poll(&p, 1, ms) > 0;
}

static int dial(const char *host, u32 port) {
    char service[8];
    if (!online()) return -1;
    snprintf(service, sizeof(service), "%lu", (unsigned long)port);
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *found;
    if (getaddrinfo(host, service, &hint, &found) != 0) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, found->ai_addr, found->ai_addrlen) != 0) { close(fd); fd = -1; }
    freeaddrinfo(found);
    return fd;
}

static bool send_all(int fd, const u8 *data, u32 len) {
    while (len) {
        if (!ready_to(fd, POLLOUT, 10000)) return false;
        int n = send(fd, data, len, 0);
        if (n <= 0) return false;
        data += n;
        len -= n;
        alive();
    }
    return true;
}

// ---- connections: small numbers, 0 is none ----

#define CONNECTIONS 8
static int sockets[CONNECTIONS + 1]; // the socket plus one, 0 when free
static int listener = -1;

static u32 keep(int fd) {
    if (fd < 0) return 0;
    for (u32 i = 1; i <= CONNECTIONS; i++)
        if (!sockets[i]) { sockets[i] = fd + 1; return i; }
    close(fd);
    return 0;
}
static int socket_of(u32 c) { return c >= 1 && c <= CONNECTIONS ? sockets[c] - 1 : -1; }

u32 nds_net_open(const char *host, u32 len, u32 port) {
    char name[128];
    if (len >= sizeof(name)) return 0;
    memcpy(name, host, len);
    name[len] = 0;
    return keep(dial(name, port));
}
u32 nds_net_send(u32 c, const u8 *data, u32 len) { int fd = socket_of(c); return fd >= 0 && send_all(fd, data, len); }
// Bytes read, 0 when nothing has arrived, -1 when the other side closed.
s32 nds_net_receive(u32 c, u8 *out, u32 room) {
    int fd = socket_of(c);
    if (fd < 0) return -1;
    if (!ready_to(fd, POLLIN, 0)) return 0;
    int n = recv(fd, out, room, 0);
    return n > 0 ? n : -1;
}
void nds_net_close(u32 c) {
    int fd = socket_of(c);
    if (fd < 0) return;
    shutdown(fd, SHUT_RDWR);
    close(fd);
    sockets[c] = 0;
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
    return keep(accept(listener, NULL, NULL));
}

// ---- HTTP/1.0, so the answer is never chunked ----

static u8 *answer;
static u32 answer_len, body_at;

// body_len -1 is a GET. Returns the status, or 0 when there is no answer.
u32 nds_http(const char *url, u32 url_len, const u8 *body, u32 body_len, u32 post) {
    char host[128], head[640];
    free(answer);
    answer = NULL;
    answer_len = body_at = 0;
    if (url_len < 8 || url_len > 400 || strncasecmp(url, "http://", 7)) return 0;
    const char *at = url + 7, *end = url + url_len, *slash = memchr(at, '/', end - at);
    if (!slash) slash = end;
    const char *colon = memchr(at, ':', slash - at);
    u32 host_len = (colon ? colon : slash) - at, port = colon ? 0 : 80;
    if (host_len == 0 || host_len >= sizeof(host)) return 0;
    if (colon) for (const char *c = colon + 1; c < slash && *c >= '0' && *c <= '9'; c++) port = port * 10 + *c - '0';
    memcpy(host, at, host_len);
    host[host_len] = 0;
    int n = snprintf(head, sizeof(head), "%s %.*s HTTP/1.0\r\nHost: %.*s\r\nUser-Agent: blood-nds\r\nConnection: close\r\n",
                     post ? "POST" : "GET", slash < end ? (int)(end - slash) : 1, slash < end ? slash : "/", (int)(slash - at), at);
    if (post) n += snprintf(head + n, sizeof(head) - n, "Content-Length: %lu\r\n", (unsigned long)body_len);
    n += snprintf(head + n, sizeof(head) - n, "\r\n");
    int fd = dial(host, port);
    if (fd < 0) return 0;
    u32 room = 0;
    bool ok = send_all(fd, (const u8 *)head, n) && (!post || send_all(fd, body, body_len));
    while (ok) {
        if (answer_len + 1 >= room) {
            room = room ? room * 2 : 8192;
            u8 *more = realloc(answer, room);
            if (!more) { ok = false; break; }
            answer = more;
        }
        if (!ready_to(fd, POLLIN, 15000)) { ok = false; break; }
        int got = recv(fd, answer + answer_len, room - answer_len - 1, 0);
        if (got == 0) break;
        if (got < 0) { ok = answer_len > 0; break; }
        answer_len += got;
        alive();
    }
    close(fd);
    if (!ok || !answer) return 0;
    answer[answer_len] = 0;
    char *blank = strstr((char *)answer, "\r\n\r\n");
    unsigned status = 0;
    if (!blank || sscanf((char *)answer, "HTTP/%*s %u", &status) != 1) return 0;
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
