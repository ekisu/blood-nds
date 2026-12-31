// A transfer and std.sys.Net must never own the same descriptor. Both tables
// are managed by the game thread. Only a completed transfer can hand it back.
#pragma once

// Only plain TCP streams enter this table. Slot zero denotes failure.
typedef struct { bool used; u8 family; int fd; Moving moving; } TransferSlot;
static TransferSlot links[CONNECTIONS + 1];

static int idle_fd(u32 c) {
    if (!c || c > CONNECTIONS || !links[c].used) return -1;
    const Moving *m = &links[c].moving;
    return m->leave || m->state == MOVES ? -1 : links[c].fd;
}

u32 nds_net_attach(int fd) {
    SockAddr peer;
    socklen_t size = sizeof(peer);
    problem = "expected a connected TCP socket";
    if (!sock_stream(fd) || getpeername(fd, &peer.sa, &size) != 0) return 0;
    problem = "too many connections";
    for (u32 c = 1; c <= CONNECTIONS; c++) {
        if (links[c].used) continue;
        problem = "cannot set transfer socket mode";
        if (sock_mode(fd, 0) != 0) return 0;
        links[c] = (TransferSlot){.used = true, .family = sock_fds[fd].family, .fd = fd};
        sock_fds[fd] = (Sock){0}; // Also drops all Poll subscriptions.
        problem = "";
        return c;
    }
    return 0;
}

int nds_net_detach(u32 c) {
    int fd = idle_fd(c);
    problem = "no idle TCP connection to detach";
    if ((u32)fd >= SOCK_FDS) return -1;
    problem = "cannot return the socket to nonblocking mode";
    if (sock_owned(fd) || sock_mode(fd, 1) != 0) return -1;
    sock_fds[fd] = (Sock){.family = links[c].family, .stream = true};
    links[c].used = false;
    problem = "";
    return fd;
}
