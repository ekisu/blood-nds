// Wi-Fi for games (net.c) and the lab app (lab.c): starting it, and whether it still works.
#pragma once
#include <dswifi9.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef SOCK_RAW
#define SOCK_RAW 3 // lwIP has it; DSWifi's header does not say so
#endif
#define WIFI_ASK_FRAMES 480 // 8 seconds
#define WIFI_MISSES 4

// DSWifi 2.1.0 starts lwIP's thread and then adds the network without lwIP's lock. When the thread
// runs before that is done, lwIP's own check stops the console, and it was so in most sign-ins of one
// game. So link.blood has both come here, and the thread waits for the end of it. Look at wifi_lwip_init in
// DSWifi when BlocksDS changes.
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

// DSWifi says "associated" for good once a connection was made: it does not notice a router that
// dropped the console, or one that no longer understands it after changing its keys. So ping the
// router every few seconds. That also keeps routers from dropping a console that says nothing.
typedef struct { int fd; u32 frames, misses; bool open, heard; u16 turn; } WifiWatch;

static void wifi_watch_end(WifiWatch *w) {
    if (w->open) close(w->fd);
    memset(w, 0, sizeof(*w));
}

// Call once a frame while connected. True when the network is gone. A network that never answered
// cannot be judged this way; then only losing the address counts.
static bool wifi_lost(WifiWatch *w) {
    if (!Wifi_GetIP()) return true;
    if (!w->open) {
        w->fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
        if (w->fd < 0) return false; // no socket left: try again in a frame
        int on = 1;
        ioctl(w->fd, FIONBIO, (char *)&on);
        w->open = true;
    }
    if (w->frames++ % 30 == 0) {
        u8 got[64];
        int n;
        while ((n = recv(w->fd, got, sizeof(got), 0)) > 0) {
            int head = (got[0] & 15) * 4; // the IP header comes along
            if (n < head + 8 || got[head] != 0 || got[head + 4] != 0xB1 || got[head + 5] != 0x0D) continue; // not an answer to us
            w->heard = true;
            w->misses = 0;
        }
    }
    if (w->frames % WIFI_ASK_FRAMES != 1) return false;
    if (w->heard && w->misses >= WIFI_MISSES) return true;
    u16 ask[8] = {htons(0x0800), 0, htons(0xB10D), htons(w->turn++)};
    u32 sum = 0;
    for (int i = 0; i < 8; i++) sum += ask[i];
    ask[1] = ~(sum + (sum >> 16));
    struct in_addr mask, dns[2];
    struct sockaddr_in router = {.sin_family = AF_INET};
    Wifi_GetIPInfo(&router.sin_addr, &mask, &dns[0], &dns[1]);
    if (router.sin_addr.s_addr) sendto(w->fd, ask, sizeof(ask), 0, (struct sockaddr *)&router, sizeof(router));
    w->misses++;
    return false;
}
