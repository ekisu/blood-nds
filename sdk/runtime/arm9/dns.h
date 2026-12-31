// DnsShim. The caller supplies online() and keep_name_servers() from net.c.
// Return a count of packed network-order addresses, or an error for dns.blood.
#pragma once
#include <string.h>

enum { DNS_OFFLINE = -1, DNS_FAILED = -2, DNS_FULL = -3, DNS_INVALID = -4 };

int nds_dns_lookup(const u8 *host, u32 len, u32 family, u8 *out, u32 room) {
    char name[254]; // std.sys.DNS_MAX_HOST_LEN plus a terminator
    if (!host || !len || len >= sizeof(name) || memchr(host, 0, len) || !out) return DNS_INVALID;
    if (family != 4 && family != 6) return DNS_INVALID;
    if (!online()) return DNS_OFFLINE;
    memcpy(name, host, len);
    name[len] = 0;
    struct addrinfo hint = {.ai_family = family == 4 ? AF_INET : AF_INET6, .ai_socktype = SOCK_STREAM};
    struct addrinfo *found = NULL;
    keep_name_servers();
    int status = getaddrinfo(name, NULL, &hint, &found);
    if (status == EAI_NONAME) return 0;
    if (status == EAI_FAIL) return DNS_FAILED;
    if (status == EAI_MEMORY) return DNS_FULL;
    if (status) return -status; // Other DSWifi EAI_* values are positive (200+).
    if (!found) return 0;

    int count = 0;
    u32 width = family == 4 ? 4 : 16;
    for (const struct addrinfo *p = found; p; p = p->ai_next) {
        if (!p->ai_addr || p->ai_family != hint.ai_family) continue;
        const void *ip;
        if (family == 4) {
            const struct sockaddr_in *a = (const void *)p->ai_addr;
            if (p->ai_addrlen < sizeof(*a) || a->sin_family != AF_INET) continue;
            ip = &a->sin_addr;
        } else {
            const struct sockaddr_in6 *a = (const void *)p->ai_addr;
            if (p->ai_addrlen < sizeof(*a) || a->sin6_family != AF_INET6) continue;
            ip = &a->sin6_addr;
        }
        if (room < width) { count = DNS_FULL; break; }
        memcpy(out, ip, width);
        out += width;
        room -= width;
        count++;
    }
    freeaddrinfo(found);
    return count;
}
