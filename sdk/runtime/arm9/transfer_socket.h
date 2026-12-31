// A transfer and std.sys.Net must never own the same descriptor. Both tables
// are managed by the game thread. Only a completed transfer can hand it back.
#pragma once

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
        links[c].link = (Link){.fd = fd, .family = sock_fds[fd].family};
        links[c].moving = (Moving){0};
        links[c].used = true;
        sock_fds[fd] = (Sock){0}; // Also drops all Poll subscriptions.
        problem = "";
        return c;
    }
    return 0;
}

int nds_net_detach(u32 c) {
    Link l = link_of(c);
    problem = "no idle TCP connection to detach";
    if ((u32)l.fd >= SOCK_FDS || l.tls || links[c].moving.state == MOVES) return -1;
    problem = "cannot return the socket to nonblocking mode";
    if (sock_owned(l.fd) || sock_mode(l.fd, 1) != 0) return -1;
    sock_fds[l.fd] = (Sock){.family = l.family, .stream = true};
    links[c].used = false;
    problem = "";
    return l.fd;
}
