// Whether Wi-Fi still works. DSWifi says "associated" for good once a connection was made: it does
// not notice a router that dropped the console, or one that no longer understands it after changing
// its keys. So ask the router's name server something every few seconds. That also keeps routers
// from dropping a console that says nothing.
#pragma once
#include <dswifi9.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define WIFI_ASK_FRAMES 480 // 8 seconds
#define WIFI_MISSES 4

typedef struct { int fd; u32 frames, misses; bool open, heard; } WifiWatch;

static void wifi_watch_end(WifiWatch *w) {
    if (w->open) close(w->fd);
    memset(w, 0, sizeof(*w));
}

// Call once a frame while connected. True when the network is gone. A network that never answered
// cannot be judged this way; then only losing the address counts.
static bool wifi_lost(WifiWatch *w) {
    if (!Wifi_GetIP()) return true;
    if (!w->open) {
        w->fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (w->fd < 0) return false; // no socket left: try again in a frame
        int on = 1;
        ioctl(w->fd, FIONBIO, (char *)&on);
        w->open = true;
    }
    if (w->frames++ % 30 == 0) {
        u8 answer[64];
        while (recv(w->fd, answer, sizeof(answer), 0) > 0) { w->heard = true; w->misses = 0; }
    }
    if (w->frames % WIFI_ASK_FRAMES != 1) return false;
    if (w->heard && w->misses >= WIFI_MISSES) return true;
    // "Who serves the root?", the shortest question any name server takes.
    static const u8 question[17] = {0xB1, 0x0D, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1};
    struct in_addr mask, to[3] = {{0}};
    Wifi_GetIPInfo(&to[0], &mask, &to[1], &to[2]);
    for (int i = 0; i < 2; i++) {
        if (!to[i].s_addr || (i && to[i].s_addr == to[0].s_addr)) continue;
        struct sockaddr_in there = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr = to[i]};
        sendto(w->fd, question, sizeof(question), 0, (struct sockaddr *)&there, sizeof(there));
    }
    w->misses++;
    return false;
}
