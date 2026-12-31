// Tests on Linux with the same Sockets/Poll bookkeeping as on the console.
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
static bool sock_online(void) { return true; }
#include "sockets.h"

// Simulate the worker state. One real transfer slot makes exhaustion deterministic.
enum { CONNECTIONS = 1, MOVES = 1 };
typedef struct { u32 state; bool leave; } Moving;
static const char *problem;
#include "transfer_socket.h"

static void handoff(int family) {
    int af = family == 4 ? AF_INET : AF_INET6;
    SockAddr addr = {0};
    socklen_t size;
    if (family == 4) {
        addr.v4.sin_family = AF_INET;
        addr.v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        size = sizeof(addr.v4);
    } else {
        addr.v6.sin6_family = AF_INET6;
        addr.v6.sin6_addr = in6addr_loopback;
        size = sizeof(addr.v6);
    }
    int listener = socket(af, SOCK_STREAM, 0);
    assert(listener >= 0 && bind(listener, &addr.sa, size) == 0);
    assert(getsockname(listener, &addr.sa, &size) == 0 && listen(listener, 1) == 0);
    int sender = nds_sock_open(family, 1);
    assert(sender >= 0 && nds_net_attach(sender) == 0 && sock_owned(sender));
    assert(connect(sender, &addr.sa, size) == 0);
    int fd = sock_keep(accept(listener, NULL, NULL), family, true, true);
    assert(fd >= 0);
    int q = nds_poll_open();
    assert(q > 0 && nds_poll_watch(q, fd, WATCH_READ, 0) == 0);
    assert(nds_net_attach(fd) == 1 && !sock_owned(fd));
    assert(idle_fd(1) == fd && nds_sock_close(fd) == SOCK_INVALID);
    assert(nds_net_attach(sender) == 0 && sock_owned(sender));
    links[1].moving.state = MOVES;
    assert(nds_net_detach(1) < 0 && links[1].used && !strcmp(problem, "no idle TCP connection to detach"));
    links[1].moving.state = 0;
    links[1].moving.leave = true;
    assert(nds_net_detach(1) < 0 && links[1].used);
    links[1].moving.leave = false;
    assert(nds_net_detach(1) == fd && sock_fds[fd].family == family && !*problem);
    assert(idle_fd(1) < 0 && nds_net_detach(1) < 0);
    assert(nds_poll_watch(q, fd, WATCH_READ, 1) == WATCH_MISSING);
    char b;
    assert(recv(fd, &b, 1, 0) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
    assert(send(sender, "x", 1, 0) == 1);
    assert(nds_poll_watch(q, fd, WATCH_READ, 0) == 0);
    u32 events[POLL_LIMIT];
    assert(nds_poll_wait(q, POLL_SLICE_MS, events, POLL_LIMIT) == 1);
    assert(recv(fd, &b, 1, 0) == 1 && b == 'x');
    assert(nds_poll_close(q) == 0);
    assert(nds_sock_close(sender) == 0 && nds_sock_close(fd) == 0);
    close(listener);
}

int main(void) {
    assert(nds_net_detach(0) < 0 && nds_net_detach(CONNECTIONS + 1) < 0);
    int udp = nds_sock_open(4, 0);
    assert(udp >= 0 && nds_net_attach(udp) == 0 && nds_sock_close(udp) == 0);
    handoff(4);
    handoff(6);
    puts("socket transfer ownership: ok");
}
