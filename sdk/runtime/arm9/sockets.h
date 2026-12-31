// SocketShim for games and the Linux loopback tests. The caller supplies sock_online().
#pragma once
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef __NDS__
// lwIP rejects MSG_NOSIGNAL in sendmsg. The DS has no SIGPIPE.
enum { SOCK_SEND_FLAGS = 0, SOCK_FDS = 32 }; // DSWifi uses 3..10, or 3..30 with nix/dswifi.patch
#else
#include <netinet/tcp.h>
#include <sys/uio.h>
enum { SOCK_SEND_FLAGS = MSG_NOSIGNAL, SOCK_FDS = 1024 };
#endif

enum {
    SOCK_AGAIN = -1, SOCK_SIZE = -2, SOCK_INVALID = -3, SOCK_IN_USE = -4, SOCK_OFFLINE = -5,
    SOCK_FAILED = -6, SOCK_FULL = -7, SOCK_UNSUPPORTED = -8, SOCK_PENDING = -9, SOCK_TIMEOUT = -10,
    SOCK_REFUSED = -11, SOCK_RESET = -12, SOCK_PIPE = -13, SOCK_UNCONNECTED = -14, SOCK_FAMILY = -15,
    SOCK_ENDPOINT = 23, SOCK_UDP4_MAX = 65507, SOCK_UDP6_MAX = 65527
};

static int sock_error(int e) {
    if (e == EWOULDBLOCK || e == EAGAIN) return SOCK_AGAIN;
    if (e == EMSGSIZE) return SOCK_SIZE;
    if (e == EBADF || e == ENOTSOCK || e == EINVAL || e == EDESTADDRREQ || e == EADDRNOTAVAIL) return SOCK_INVALID;
    if (e == EADDRINUSE) return SOCK_IN_USE;
    if (e == ENETDOWN || e == ENETUNREACH || e == ENETRESET || e == EHOSTUNREACH || e == EHOSTDOWN) return SOCK_OFFLINE;
    if (e == ENOBUFS || e == ENOMEM || e == EMFILE || e == ENFILE) return SOCK_FULL;
    if (e == ENOSYS || e == ENOTSUP || e == EOPNOTSUPP || e == ENOPROTOOPT || e == EPROTONOSUPPORT) return SOCK_UNSUPPORTED;
    if (e == EINPROGRESS || e == EALREADY) return SOCK_PENDING;
    if (e == ETIMEDOUT) return SOCK_TIMEOUT;
    if (e == ECONNREFUSED) return SOCK_REFUSED;
    if (e == ECONNRESET || e == ECONNABORTED) return SOCK_RESET;
    if (e == EPIPE || e == ESHUTDOWN) return SOCK_PIPE;
    if (e == ENOTCONN) return SOCK_UNCONNECTED;
    if (e == EAFNOSUPPORT) return SOCK_FAMILY;
    return SOCK_FAILED;
}

static int sock_result(int n) { return n < 0 ? sock_error(errno) : n; }

// Keep descriptors from other services (including the Wi-Fi watch) out of this API.
typedef struct { u8 family; bool stream, listener; } Sock;
static Sock sock_fds[SOCK_FDS];
static bool sock_owned(int fd) { return (u32)fd < SOCK_FDS && sock_fds[fd].family; }
static bool sock_data(int fd) { return sock_owned(fd) && !sock_fds[fd].listener; }
static bool sock_stream(int fd) { return sock_data(fd) && sock_fds[fd].stream; }
static u32 sock_udp_max(int fd) { return sock_fds[fd].family == 4 ? SOCK_UDP4_MAX : SOCK_UDP6_MAX; }

static int sock_mode(int fd, int on) { return sock_result(ioctl(fd, FIONBIO, (void *)&on)); }
static int sock_nodelay(int fd) {
    int on = 1;
    return sock_result(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)));
}

static int sock_keep(int fd, u32 family, bool stream, bool nonblocking) {
    if (fd < 0) return sock_error(errno);
    int status = fd >= SOCK_FDS ? SOCK_FULL : sock_mode(fd, nonblocking);
    if (status < 0) { close(fd); return status; }
    sock_fds[fd] = (Sock){.family = family, .stream = stream};
    return fd;
}

int nds_sock_open(u32 family, u32 stream) {
    if (family != 4 && family != 6) return SOCK_FAMILY;
    if (stream > 1) return SOCK_INVALID;
    if (!sock_online()) return SOCK_OFFLINE;
    int fd = socket(family == 4 ? AF_INET : AF_INET6, stream ? SOCK_STREAM : SOCK_DGRAM, 0);
    return sock_keep(fd, family, stream, !stream);
}

int nds_sock_close(int fd) {
    if (!sock_owned(fd)) return SOCK_INVALID;
    sock_fds[fd] = (Sock){0}; // Blood consumes the descriptor even on error.
    return sock_result(close(fd));
}

int nds_sock_nonblocking(int fd, u32 on) {
    if (!sock_owned(fd) || on > 1) return SOCK_INVALID;
    return sock_mode(fd, on);
}

int nds_sock_v6_only(int fd, u32 on) {
    if (!sock_owned(fd) || on > 1) return SOCK_INVALID;
    if (sock_fds[fd].family != 6) return SOCK_FAMILY;
    int value = on;
    return sock_result(setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &value, sizeof(value)));
}

typedef union { struct sockaddr sa; struct sockaddr_in v4; struct sockaddr_in6 v6; } SockAddr;

// The wire address and port are already in network order. Scope is a host integer in sockaddr_in6.
static int sock_address(int fd, const u8 *addr, u32 len, bool remote, SockAddr *to) {
    if (!sock_owned(fd) || !addr || len != SOCK_ENDPOINT) return SOCK_INVALID;
    if (addr[0] != sock_fds[fd].family) return SOCK_FAMILY;
    // lwIP treats an unspecified destination as the connected peer in sendto.
    if (remote && ((!addr[17] && !addr[18]) || !memcmp(addr + 1, (u8[16]){0}, 16))) return SOCK_INVALID;
    memset(to, 0, sizeof(*to));
    if (addr[0] == 4) {
        for (int i = 5; i < 17; i++) if (addr[i]) return SOCK_INVALID;
        for (int i = 19; i < 23; i++) if (addr[i]) return SOCK_INVALID;
        to->v4.sin_family = AF_INET;
        memcpy(&to->v4.sin_addr, addr + 1, 4);
        memcpy(&to->v4.sin_port, addr + 17, 2);
        return sizeof(to->v4);
    }
    u32 scope;
    memcpy(&scope, addr + 19, 4);
    to->v6.sin6_scope_id = ntohl(scope);
#ifdef __NDS__
    if (to->v6.sin6_scope_id > 255) return SOCK_INVALID;
#endif
    to->v6.sin6_family = AF_INET6;
    memcpy(&to->v6.sin6_addr, addr + 1, 16);
    memcpy(&to->v6.sin6_port, addr + 17, 2);
    return sizeof(to->v6);
}

int nds_sock_bind(int fd, const u8 *addr, u32 len) {
    SockAddr here;
    int size = sock_address(fd, addr, len, false, &here);
    if (size < 0) return size;
    if (!sock_online()) return SOCK_OFFLINE;
    return sock_result(bind(fd, &here.sa, size));
}

int nds_sock_local_port(int fd) {
    if (!sock_owned(fd)) return SOCK_INVALID;
    SockAddr here;
    socklen_t size = sizeof(here);
    if (getsockname(fd, &here.sa, &size) < 0) return sock_error(errno);
    if (here.sa.sa_family == AF_INET && size == sizeof(here.v4)) return ntohs(here.v4.sin_port);
    if (here.sa.sa_family == AF_INET6 && size == sizeof(here.v6)) return ntohs(here.v6.sin6_port);
    return SOCK_FAILED;
}

int nds_sock_listen(int fd, const u8 *addr, u32 len, int backlog, u32 reuse_addr) {
    if (!sock_stream(fd) || backlog < 0 || reuse_addr > 1) return SOCK_INVALID;
    int on = reuse_addr;
    if (on && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0) return sock_error(errno);
    int status = nds_sock_bind(fd, addr, len);
    if (status < 0) return status;
    if (listen(fd, backlog) < 0) return sock_error(errno);
    sock_fds[fd].listener = true;
    return 0;
}

int nds_sock_accept(int fd, u32 nonblocking) {
    if (!sock_owned(fd) || !sock_fds[fd].listener || nonblocking > 1) return SOCK_INVALID;
    if (!sock_online()) return SOCK_OFFLINE;
    // Leave the listener's mode alone. Only the new stream gets the requested mode.
    if (nonblocking) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int n = poll(&p, 1, 0);
        if (n < 0) return sock_error(errno);
        if (!n) return SOCK_AGAIN;
        if (p.revents & POLLNVAL) return SOCK_INVALID;
        if (p.revents & (POLLERR | POLLHUP)) return SOCK_FAILED;
        if (!(p.revents & POLLIN)) return SOCK_AGAIN;
    }
    int peer = sock_keep(accept(fd, NULL, NULL), sock_fds[fd].family, true, nonblocking);
    if (peer < 0) return peer;
    int status = sock_nodelay(peer);
    if (status < 0) { nds_sock_close(peer); return status; }
    return peer;
}

static int sock_wait_connect(int fd, int ms) {
    struct pollfd p = {.fd = fd, .events = POLLOUT};
    int n = poll(&p, 1, ms);
    if (n < 0) return sock_error(errno);
    if (!n) return SOCK_PENDING;
    if (p.revents & POLLNVAL) return SOCK_INVALID;
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0) return sock_error(errno);
    if (error) return sock_error(error);
    if (p.revents & (POLLERR | POLLHUP)) return SOCK_RESET;
    return p.revents & POLLOUT ? sock_nodelay(fd) : SOCK_PENDING;
}

int nds_sock_finish(int fd) {
    if (!sock_stream(fd)) return SOCK_INVALID;
    return sock_wait_connect(fd, 0);
}

int nds_sock_connect(int fd, const u8 *addr, u32 len, int wait_ms) {
    if (!sock_data(fd) || wait_ms < -2) return SOCK_INVALID;
    SockAddr to;
    int size = sock_address(fd, addr, len, true, &to);
    if (size < 0) return size;
    if (!sock_online()) return SOCK_OFFLINE;
    // A connected UDP socket just remembers its peer. Keep its current mode.
    if (!sock_fds[fd].stream) return sock_result(connect(fd, &to.sa, size));
    // -2 preserves the caller's mode; -1 blocks; a deadline uses nonblocking connect and poll.
    if (wait_ms != -2) {
        int status = sock_mode(fd, wait_ms >= 0);
        if (status < 0) return status;
    }
    int status = connect(fd, &to.sa, size) == 0 ? sock_nodelay(fd) : sock_error(errno);
    if (wait_ms >= 0) {
        if (status == SOCK_PENDING) status = sock_wait_connect(fd, wait_ms);
        int restored = sock_mode(fd, 0);
        if (status == SOCK_PENDING) return SOCK_TIMEOUT;
        if (status == 0) return restored;
    }
    return status;
}

// A short stream write can be resumed. A datagram must never turn into two packets.
static int sock_sent(int fd, int n, u32 len) {
    if (n < 0) return sock_error(errno);
    return sock_fds[fd].stream || (u32)n == len ? n : SOCK_FAILED;
}

int nds_sock_send_to(int fd, const u8 *addr, u32 len, const u8 *data, u32 count) {
    SockAddr to;
    int size = sock_address(fd, addr, len, true, &to);
    if (size < 0) return size;
    if (sock_fds[fd].stream || (!data && count)) return SOCK_INVALID;
    if (count > sock_udp_max(fd)) return SOCK_SIZE;
    if (!sock_online()) return SOCK_OFFLINE;
    const u8 empty = 0;
    return sock_sent(fd, sendto(fd, count ? data : &empty, count, 0, &to.sa, size), count);
}

int nds_sock_recv_from(int fd, u8 *out, u32 room) {
    if (!sock_owned(fd) || sock_fds[fd].stream || !out || room <= SOCK_ENDPOINT ||
        room > SOCK_UDP6_MAX + 1 + SOCK_ENDPOINT) return SOCK_INVALID;
    if (!sock_online()) return SOCK_OFFLINE;
    // Blood checks for truncation with one extra payload byte. The sender follows at a fixed offset.
    u32 capacity = room - SOCK_ENDPOINT;
    SockAddr from;
    socklen_t size = sizeof(from);
    int n = recvfrom(fd, out, capacity, 0, &from.sa, &size);
    if (n < 0) return sock_error(errno);
    u8 *addr = out + capacity;
    if (from.sa.sa_family == AF_INET && size == sizeof(from.v4)) {
        memset(addr, 0, SOCK_ENDPOINT);
        addr[0] = 4;
        memcpy(addr + 1, &from.v4.sin_addr, 4);
        memcpy(addr + 17, &from.v4.sin_port, 2);
    } else if (from.sa.sa_family == AF_INET6 && size == sizeof(from.v6)) {
        u32 scope = htonl(from.v6.sin6_scope_id);
        addr[0] = 6;
        memcpy(addr + 1, &from.v6.sin6_addr, 16);
        memcpy(addr + 17, &from.v6.sin6_port, 2);
        memcpy(addr + 19, &scope, 4);
    } else return SOCK_FAILED;
    return n;
}

int nds_sock_send(int fd, const u8 *data, u32 len) {
    if (!sock_data(fd) || (!data && len) || len > INT_MAX) return SOCK_INVALID;
    if (!sock_fds[fd].stream && len > sock_udp_max(fd)) return SOCK_SIZE;
    const u8 empty = 0;
    return sock_sent(fd, send(fd, len ? data : &empty, len, SOCK_SEND_FLAGS), len);
}

int nds_sock_send_pair(int fd, const u8 *a, u32 na, const u8 *b, u32 nb) {
    if (!na) return nds_sock_send(fd, b, nb);
    if (!nb) return nds_sock_send(fd, a, na);
    if (!sock_data(fd) || !a || !b || na > INT_MAX || nb > INT_MAX - na) return SOCK_INVALID;
    if (!sock_fds[fd].stream && na + nb > sock_udp_max(fd)) return SOCK_SIZE;
    struct iovec parts[] = {{(void *)a, na}, {(void *)b, nb}};
    struct msghdr msg = {.msg_iov = parts, .msg_iovlen = 2};
    return sock_sent(fd, sendmsg(fd, &msg, SOCK_SEND_FLAGS), na + nb);
}

int nds_sock_recv(int fd, u8 *out, u32 room) {
    if (!sock_data(fd) || (!out && room) || room > INT_MAX) return SOCK_INVALID;
    return room ? sock_result(recv(fd, out, room, 0)) : 0;
}

int nds_sock_readable(int fd) {
    if (!sock_owned(fd)) return SOCK_INVALID;
#ifdef FIONREAD
    int bytes = 0;
    if (ioctl(fd, FIONREAD, (void *)&bytes) == 0) return bytes < 0 ? SOCK_FAILED : bytes;
    // Some lwIP configurations define the ioctl but omit its handler.
    if (errno != EINVAL && errno != ENOTTY) return sock_error(errno);
#endif
    return SOCK_UNSUPPORTED;
}

int nds_sock_shutdown_write(int fd) {
    if (!sock_stream(fd)) return SOCK_INVALID;
    return sock_result(shutdown(fd, SHUT_WR));
}
