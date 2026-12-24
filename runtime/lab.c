// The lab: an app that stays open on a DSi and runs the ROMs a computer sends over Wi-Fi.
// `blood-nds lab` is the other side. Each ROM starts from a clean restart, and one built for the
// lab (NDS_LAB in runtime.c) leaves its results in /lab and restarts into this app.
//
// One client at a time, on TCP port 5050. Requests are lines; paths stay inside /lab/:
//   INFO                -> OK lab VERSION, and how Wi-Fi has been
//   PUT /lab/x SIZE     -> OK, after SIZE bytes; until then the old file stays
//   GET /lab/x          -> OK SIZE, then the bytes
//   DEL /lab/x          -> OK
//   RUN /lab/x          -> OK, then the console restarts into it
//   DROP                -> OK, then Wi-Fi goes away, to test that it comes back
// A failed request answers NO and a reason. A client that says nothing for 20 seconds is dropped.
#include <dswifi9.h>
#include <errno.h>
#include <fat.h>
#include <nds.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "unlaunch.h"
#include "wifi.h"

#define VERSION 2
#define PORT 5050
#define CHUNK 32768
#define PATIENCE 200 // tenths of a second without a byte

static u8 chunk[CHUNK] __attribute__((aligned(32)));
static PrintConsole status_screen, log_screen;
static u32 losses, seconds_lost;
static WifiWatch watch;
static bool dropped; // a computer asked for it
static vu32 frames;
static void count_frame(void) { frames++; }

// ---- what the screens say: the state on top, what happened below ----

static void state(const char *line, const char *more) {
    consoleSelect(&status_screen);
    consoleClear();
    printf("\n blood-nds lab %d\n\n %s\n %s\n\n Wi-Fi lost %lu times\n\n Leave this open. START exits.", VERSION, line, more, losses);
    fflush(stdout);
    consoleSelect(&log_screen);
}

static void note(const char *form, ...) {
    char text[100];
    va_list args;
    va_start(args, form);
    vsnprintf(text, sizeof(text), form, args);
    va_end(args);
    time_t now = time(NULL);
    struct tm t;
    gmtime_r(&now, &t);
    printf("%02d:%02d %.90s\n", t.tm_hour, t.tm_min, text);
}

// Kept on the card too, so a computer can ask what happened: GET /lab/lab.log
static void remember(const char *text) {
    note("%s", text);
    FILE *f = fopen("sd:/lab/lab.log", "ab");
    if (!f) return;
    time_t now = time(NULL);
    struct tm t;
    gmtime_r(&now, &t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d %s\n", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, text);
    fclose(f);
}

static void keys(void) {
    scanKeys();
    if (keysDown() & KEY_START) exit(0);
}
static void frame(void) {
    cothread_yield_irq(IRQ_VBLANK);
    keys();
}

static _Noreturn void give_up(const char *why) {
    state("Stopped:", why);
    while (1) frame();
}

// ---- a client, which may vanish at any moment ----

static bool ready_to(int fd, short what) {
    for (int i = 0; i < PATIENCE; i++) {
        struct pollfd p = {.fd = fd, .events = what};
        int n = poll(&p, 1, 100);
        if (n > 0) return true;
        keys();
        if (n < 0 || !Wifi_GetIP()) return false;
    }
    return false;
}

static bool send_all(int fd, const void *data, size_t len) {
    const u8 *at = data;
    while (len) {
        if (!ready_to(fd, POLLOUT)) return false;
        int n = send(fd, at, len, 0);
        if (n <= 0) return false;
        at += n;
        len -= n;
    }
    return true;
}
static int receive(int fd, void *out, size_t room) { return ready_to(fd, POLLIN) ? recv(fd, out, room, 0) : -1; }

static bool say(int fd, const char *line) { return send_all(fd, line, strlen(line)); }

// One request line, without its newline.
static bool read_line(int fd, char *out, size_t room) {
    size_t n = 0;
    while (n + 1 < room) {
        char c;
        if (receive(fd, &c, 1) != 1) return false;
        if (c == '\n') { out[n] = 0; return true; }
        out[n++] = c;
    }
    return false;
}

static bool put(int fd, const char *path, u32 size) {
    char part[220];
    snprintf(part, sizeof(part), "%s.part", path);
    FILE *f = fopen(part, "wb");
    bool ok = f != NULL;
    u32 left = size;
    while (left) {
        u32 have = 0, want = left < CHUNK ? left : CHUNK;
        while (have < want) {
            int n = receive(fd, chunk + have, want - have);
            if (n <= 0) { if (f) fclose(f); remove(part); return false; }
            have += n;
        }
        if (ok) ok = fwrite(chunk, 1, have, f) == have;
        left -= have;
    }
    if (f && fclose(f) != 0) ok = false;
    if (ok) {
        remove(path);
        ok = rename(part, path) == 0;
    } else remove(part);
    return say(fd, ok ? "OK\n" : "NO cannot write to the SD card\n");
}

static bool get(int fd, const char *path) {
    struct stat st;
    FILE *f = stat(path, &st) == 0 ? fopen(path, "rb") : NULL;
    if (!f) return say(fd, "NO no such file\n");
    char line[32];
    snprintf(line, sizeof(line), "OK %lu\n", (unsigned long)st.st_size);
    bool ok = say(fd, line);
    size_t n;
    while (ok && (n = fread(chunk, 1, CHUNK, f)) > 0) ok = send_all(fd, chunk, n);
    fclose(f);
    return ok;
}

static void run(int fd, const char *path) {
    char disk[220];
    say(fd, "OK\n");
    shutdown(fd, SHUT_RDWR);
    close(fd);
    for (int i = 0; i < 30; i++) cothread_yield_irq(IRQ_VBLANK); // let the answer leave
    Wifi_DisconnectAP();
    for (int i = 0; i < 10; i++) cothread_yield_irq(IRQ_VBLANK);
    snprintf(disk, sizeof(disk), "sdmc:%s", path);
    unlaunch_boot(disk);
    give_up("could not restart");
}

static void serve(int fd) {
    char line[256], path[200], disk[210];
    while (read_line(fd, line, sizeof(line))) {
        unsigned long size = 0;
        if (!strcmp(line, "INFO")) {
            snprintf(disk, sizeof(disk), "OK lab %d, DSi mode, open for %lu s, Wi-Fi lost %lu times for %lu s, router %s\n",
                     VERSION, frames / 60, losses, seconds_lost, !watch.heard ? "silent" : watch.misses > 1 ? "slow" : "answers");
            if (!say(fd, disk)) return;
            continue;
        }
        if (!strcmp(line, "DROP")) {
            dropped = say(fd, "OK\n");
            return;
        }
        if (strlen(line) < 5 || sscanf(line + 4, "%199s %lu", path, &size) < 1 || strncmp(path, "/lab/", 5) || strstr(path, "..")) {
            if (!say(fd, "NO bad request\n")) return;
            continue;
        }
        u32 start = frames;
        note("%.24s", line);
        snprintf(disk, sizeof(disk), "sd:%s", path);
        bool ok;
        if (!strncmp(line, "PUT ", 4)) ok = put(fd, disk, size);
        else if (!strncmp(line, "GET ", 4)) ok = get(fd, disk);
        else if (!strncmp(line, "DEL ", 4)) { remove(disk); ok = say(fd, "OK\n"); }
        else if (!strncmp(line, "RUN ", 4)) {
            if (access(disk, F_OK) == 0) run(fd, path);
            ok = say(fd, "NO no such file\n");
        } else ok = say(fd, "NO bad request\n");
        u32 took = (frames - start) / 6;
        note(ok ? " done in %lu.%lu s" : " the computer went away (%lu.%lu s)", took / 10, took % 10);
        if (!ok) return;
    }
}

// ---- Wi-Fi ----

static bool join(void) {
    Wifi_AutoConnect();
    int status;
    for (int i = 0; i < 60 * 40; i++) {
        status = Wifi_AssocStatus();
        // An IPv6 address alone counts as connected; the lab needs the IPv4 one.
        if (status == ASSOCSTATUS_ASSOCIATED && Wifi_GetIP()) return true;
        if (status == ASSOCSTATUS_CANNOTCONNECT) break;
        frame();
    }
    Wifi_DisconnectAP();
    for (int i = 0; i < 120; i++) frame();
    return false;
}

static void connect_wifi(u32 start) {
    static bool before;
    char text[60];
    while (1) {
        state("Connecting to Wi-Fi...", "");
        if (join()) break;
        note("no Wi-Fi, trying again");
        // What a new start fixes, trying again may not.
        if (before && frames - start > 60 * 240) {
            remember("no Wi-Fi for 4 minutes: restarting the lab");
            unlaunch_boot("sdmc:/lab/lab.nds");
        }
    }
    struct in_addr ip = {.s_addr = Wifi_GetIP()}; // Wifi_GetIPInfo crashes on null outputs
    snprintf(text, sizeof(text), "Ready at %s", inet_ntoa(ip));
    state(text, "");
    if (before) {
        u32 took = (frames - start) / 60;
        seconds_lost += took;
        snprintf(text, sizeof(text), "Wi-Fi back after %lu s at %s", took, inet_ntoa(ip));
    }
    remember(text);
    before = true;
}

static int open_listener(void) {
    struct sockaddr_in here = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    for (int turn = 0; turn < 30; turn++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0), on = 1;
        if (fd >= 0) {
            // Connections that just ended hold the port for two minutes otherwise.
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
            ioctl(fd, FIONBIO, (char *)&on);
            if (bind(fd, (struct sockaddr *)&here, sizeof(here)) == 0 && listen(fd, 2) == 0) return fd;
            close(fd);
        }
        for (int i = 0; i < 300; i++) frame();
    }
    remember("cannot listen: restarting the lab");
    unlaunch_boot("sdmc:/lab/lab.nds");
    give_up("could not restart");
}

int main(void) {
    defaultExceptionHandler();
    videoSetMode(MODE_0_2D);
    videoSetModeSub(MODE_0_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    lcdMainOnTop();
    consoleInit(&status_screen, 0, BgType_Text4bpp, BgSize_T_256x256, 31, 0, true, true);
    consoleInit(&log_screen, 0, BgType_Text4bpp, BgSize_T_256x256, 31, 0, false, true);
    irqSet(IRQ_VBLANK, count_frame);
    if (!isDSiMode()) give_up("open this in DSi mode");
    if (!fatInitDefault()) give_up("no SD card");
    mkdir("sd:/lab", 0777);
    struct stat st;
    if (stat("sd:/lab/lab.log", &st) == 0 && st.st_size > 65536) remove("sd:/lab/lab.log");
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) give_up("Wi-Fi did not start");
    connect_wifi(frames);

    int listener = open_listener();
    while (1) {
        frame();
        if (dropped || wifi_lost(&watch)) {
            losses++;
            remember(dropped ? "Wi-Fi dropped on request" : Wifi_GetIP() ? "Wi-Fi stopped answering" : "Wi-Fi lost");
            wifi_watch_end(&watch);
            close(listener);
            dropped = false;
            u32 start = frames;
            Wifi_DisconnectAP();
            for (int i = 0; i < 60 || (Wifi_GetIP() && i < 600); i++) frame(); // the address goes when it is really off
            if (Wifi_GetIP()) remember("Wi-Fi does not let go");
            connect_wifi(start);
            listener = open_listener();
        }
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) continue;
        int on = 1;
        ioctl(fd, FIONBIO, (char *)&on);
        serve(fd);
        close(fd);
    }
}
