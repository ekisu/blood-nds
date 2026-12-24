// The lab: an app that stays open on a DSi and runs the ROMs a computer sends over Wi-Fi.
// `blood-nds lab` is the other side. Each ROM starts from a clean restart, and one built for the
// lab (NDS_LAB in runtime.c) leaves its results in /lab and restarts into this app.
//
// One client at a time, on TCP port 5050. Requests are lines; paths stay inside /lab/:
//   INFO                -> OK text
//   PUT /lab/x SIZE     -> OK, after SIZE bytes
//   GET /lab/x          -> OK SIZE, then the bytes
//   DEL /lab/x          -> OK
//   RUN /lab/x          -> OK, then the console restarts into it
// A failed request answers NO and a reason.
#include <dswifi9.h>
#include <errno.h>
#include <fat.h>
#include <nds.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "unlaunch.h"

#define PORT 5050
#define CHUNK 32768

static u8 chunk[CHUNK] __attribute__((aligned(32)));

static void frame(void) {
    cothread_yield_irq(IRQ_VBLANK);
    scanKeys();
    if (keysDown() & KEY_START) exit(0);
}

static _Noreturn void give_up(const char *why) {
    printf("\n %s\n\n START leaves.\n", why);
    while (1) frame();
}

static bool send_all(int fd, const void *data, size_t len) {
    const u8 *at = data;
    while (len) {
        int n = send(fd, at, len, 0);
        if (n <= 0) return false;
        at += n;
        len -= n;
    }
    return true;
}

static bool say(int fd, const char *line) { return send_all(fd, line, strlen(line)); }

// One request line, without its newline.
static bool read_line(int fd, char *out, size_t room) {
    size_t n = 0;
    while (n + 1 < room) {
        char c;
        if (recv(fd, &c, 1, 0) != 1) return false;
        if (c == '\n') { out[n] = 0; return true; }
        out[n++] = c;
    }
    return false;
}

static bool put(int fd, const char *path, u32 size) {
    FILE *f = fopen(path, "wb");
    bool ok = f != NULL;
    u32 left = size;
    while (left) {
        u32 have = 0, want = left < CHUNK ? left : CHUNK;
        while (have < want) {
            int n = recv(fd, chunk + have, want - have, 0);
            if (n <= 0) { if (f) fclose(f); return false; }
            have += n;
        }
        if (ok) ok = fwrite(chunk, 1, have, f) == have;
        left -= have;
    }
    if (f && fclose(f) != 0) ok = false;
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

static void serve(int fd) {
    char line[256], path[200], disk[210];
    while (read_line(fd, line, sizeof(line))) {
        unsigned long size = 0;
        if (!strcmp(line, "INFO")) {
            snprintf(disk, sizeof(disk), "OK lab 1, %s mode\n", isDSiMode() ? "DSi" : "DS");
            if (!say(fd, disk)) return;
            continue;
        }
        if (sscanf(line + 4, "%199s %lu", path, &size) < 1 || strncmp(path, "/lab/", 5) || strstr(path, "..")) {
            if (!say(fd, "NO bad request\n")) return;
            continue;
        }
        printf(" %.30s\n", line);
        snprintf(disk, sizeof(disk), "sd:%s", path);
        bool ok;
        if (!strncmp(line, "PUT ", 4)) ok = put(fd, disk, size);
        else if (!strncmp(line, "GET ", 4)) ok = get(fd, disk);
        else if (!strncmp(line, "DEL ", 4)) { remove(disk); ok = say(fd, "OK\n"); }
        else if (!strncmp(line, "RUN ", 4)) {
            if (access(disk, F_OK) != 0) { ok = say(fd, "NO no such file\n"); goto next; }
            say(fd, "OK\n");
            shutdown(fd, SHUT_RDWR);
            close(fd);
            for (int i = 0; i < 30; i++) cothread_yield_irq(IRQ_VBLANK); // let the answer leave
            Wifi_DisconnectAP();
            for (int i = 0; i < 10; i++) cothread_yield_irq(IRQ_VBLANK);
            snprintf(disk, sizeof(disk), "sdmc:%s", path);
            unlaunch_boot(disk);
            give_up("Could not restart.");
        } else ok = say(fd, "NO bad request\n");
    next:
        if (!ok) return;
    }
}

int main(void) {
    defaultExceptionHandler();
    consoleDemoInit();
    printf("\n blood-nds lab\n\n");
    if (!isDSiMode()) give_up("Open this in DSi mode.");
    if (!fatInitDefault()) give_up("No SD card.");
    mkdir("sd:/lab", 0777);
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) give_up("Wi-Fi did not start.");

    while (1) {
        printf(" connecting to Wi-Fi\n");
        Wifi_AutoConnect();
        int status, waited = 0;
        while ((status = Wifi_AssocStatus()) != ASSOCSTATUS_ASSOCIATED && status != ASSOCSTATUS_CANNOTCONNECT && ++waited < 60 * 40)
            frame();
        // An IPv6 address alone counts as connected; the lab needs the IPv4 one.
        for (int i = 0; status == ASSOCSTATUS_ASSOCIATED && !Wifi_GetIP() && i < 60 * 15; i++) frame();
        if (status == ASSOCSTATUS_ASSOCIATED && Wifi_GetIP()) break;
        printf(" failed (%d), trying again\n", status);
        Wifi_DisconnectAP();
        for (int i = 0; i < 120; i++) frame();
    }

    struct in_addr ip = {.s_addr = Wifi_GetIP()}; // Wifi_GetIPInfo crashes on null outputs
    printf("\n ready at %s\n Leave this open. START exits.\n\n", inet_ntoa(ip));

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    ioctl(listener, FIONBIO, (char *)&on);
    struct sockaddr_in here = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    if (bind(listener, (struct sockaddr *)&here, sizeof(here)) != 0 || listen(listener, 2) != 0) give_up("Cannot listen.");
    while (1) {
        frame();
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) continue;
        int off = 0;
        ioctl(fd, FIONBIO, (char *)&off);
        serve(fd);
        close(fd);
    }
}
