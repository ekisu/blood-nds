// The lab: an app that stays open on a DSi and runs the ROMs a computer sends over Wi-Fi.
// `blood-nds lab` is the other side. Each ROM starts from a clean restart, and one built for the
// lab (NDS_LAB in runtime.c) leaves its results in /lab and restarts into this app.
//
// One client at a time, on TCP port 5050. Requests are lines. Paths of these stay inside /lab/:
//   INFO                -> OK lab VERSION, and how Wi-Fi has been
//   PUT /lab/x SIZE     -> OK, after SIZE bytes; until then the old file stays
//   GET /lab/x          -> OK SIZE, then the bytes
//   DEL /lab/x          -> OK
//   RUN /lab/x          -> OK, then the console restarts into it
//   DROP                -> OK, then Wi-Fi goes away, to test that it comes back
// Since version 3, for any file on the card, by its whole path, which goes last and may have spaces:
//   STAT PATH           -> OK SIZE TIME, OK folder, or NO no such file
//   SUM FROM COUNT PATH -> OK SIZE N, then for each of N pieces of 64 KB, from number FROM on, 16 bytes of
//                          MD5 and the first 32 of its own, or zeros for one that is shorter, so that a
//                          small file with a password shows nothing of it. COUNT 0 is all the rest
//   SEND FROM SIZE PATH -> OK, or NO before any byte. The bytes from FROM to SIZE go to PATH.lab-part, and
//                          then comes OK. After a cut they stay
//   MOVE new|over SIZE PATH -> OK SIZE TIME: PATH.lab-part, of SIZE bytes, is PATH now. Only over takes the
//                          place of a file
//   APPLY               -> lines "+ BYTES" while it works, then OK SIZE TIME: does the patch that was sent to
//                          /lab/patch.bin (see lab_files.h)
//   DROPPART PATH       -> OK: removes PATH.lab-part
//   FOLDER PATH         -> OK: makes the folder and those above it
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

#ifdef NDS_EMU
#include "emu.h"
#endif
#include "lab_files.h"
#include "unlaunch.h"
#include "wifi.h"

#define VERSION 3
#define PORT 5050
#define PATIENCE 200 // tenths of a second without a byte

static PrintConsole status_screen, log_screen;
static u32 losses, seconds_lost;
static WifiWatch watch;
static bool dropped; // a computer asked for it
static vu32 frames;
#ifdef NDS_EMU
// On the emulator (tests/lab-emu) nobody can call the console, so it calls the computer, and a restart is the end.
static EmuBox emu_box __attribute__((aligned(32), used)) = {.magic = EMU_MAGIC};
#define box ((volatile EmuBox *)memUncached(&emu_box))
static void count_frame(void) { frames++; box->frames++; }
#define EMU_PORT 5051
static void emu_say(const char *text) {
    static char line[PATH_ROOM + 40]; // the emulator reads it from main memory, where the stack is not
    snprintf(line, sizeof(line), "nds> %s", text);
    nocashMessage(line);
}
static void restart(const char *path) {
    emu_say("restarts into");
    emu_say(path);
    box->state = EMU_ENDED;
    while (1) cothread_yield_irq(IRQ_VBLANK);
}
#else
static void count_frame(void) { frames++; }
#define restart unlaunch_boot
#endif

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
#ifdef NDS_EMU
    emu_say(text);
#endif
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

// Says on the top screen how far a long one is.
static void show_progress(const char *what, u32 done, u32 size, bool start) {
    static u32 next;
    if (!start && frames < next) return;
    next = frames + 60;
    char text[40];
    snprintf(text, sizeof(text), "%lu of %lu KB", done / 1024, size / 1024);
    state(what, text);
}

// Bytes from `from` to `size` of a file, from the computer to the card. False when the computer went away.
// The card refusing them is in *good, after all of them came.
static bool take(int fd, int file, u32 from, u32 size, bool *good) {
    if (file < 0 || !belt_start(file, belt_write)) { *good = false; return false; }
    bool there = true;
    u32 i = 0;
    show_progress("Receiving", from, size, true);
    while (from < size && there) {
        cosema_wait(&belt.free);
        u32 have = 0, want = size - from < PIECE ? size - from : PIECE;
        while (have < want) {
            int n = receive(fd, belt.room[i] + have, want - have);
            if (n <= 0) { there = false; break; }
            have += n;
        }
        // What came before a cut is kept in whole pieces
        if (have < want) { cosema_signal(&belt.free); break; }
        belt.size[i] = have;
        cosema_signal(&belt.full);
        from += have;
        i = (i + 1) % ROOMS;
        show_progress("Receiving", from, size, false);
    }
    cosema_wait(&belt.free);
    belt.size[i] = 0;
    cosema_signal(&belt.full);
    belt_end();
    *good = !belt.bad;
    return there;
}

static bool put(int fd, const char *path, u32 size) {
    char part[220];
    snprintf(part, sizeof(part), "%s.part", path);
    int file = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool good = false, there = take(fd, file, 0, size, &good);
    if (file >= 0 && close(file) != 0) good = false;
    if (good && there) {
        remove(path);
        good = rename(part, path) == 0;
    } else remove(part);
    if (file < 0) { // the bytes still come, and would be taken for requests
        say(fd, "NO cannot write to the SD card\n");
        return false;
    }
    return there && say(fd, good ? "OK\n" : "NO cannot write to the SD card\n");
}

static bool get(int fd, const char *path) {
    struct stat st;
    int file = stat(path, &st) == 0 ? open(path, O_RDONLY) : -1;
    if (file < 0) return say(fd, "NO no such file\n");
    char line[32];
    snprintf(line, sizeof(line), "OK %lu\n", (unsigned long)st.st_size);
    bool ok = say(fd, line) && belt_start(file, belt_read);
    if (ok) {
        for (u32 i = 0;; i = (i + 1) % ROOMS) {
            cosema_wait(&belt.full);
            if (!belt.size[i]) break;
            ok = ok && send_all(fd, belt.room[i], belt.size[i]);
            if (!ok) belt.leave = true;
            cosema_signal(&belt.free);
        }
        belt_end();
        ok = ok && !belt.bad;
    }
    close(file);
    return ok;
}

// ---- any file on the card ----

static bool say_file(int fd, const char *path) {
    struct stat st;
    char line[48];
    if (!file_there(path, &st)) return say(fd, "NO no such file\n");
    if (S_ISDIR(st.st_mode)) return say(fd, "OK folder\n");
    snprintf(line, sizeof(line), "OK %lu %lu\n", (unsigned long)st.st_size, (unsigned long)(u32)st.st_mtime);
    return say(fd, line);
}
static bool refuse(int fd, const char *why) {
    char line[120];
    snprintf(line, sizeof(line), "NO %s\n", why);
    note(" no: %s", why);
    return say(fd, line);
}

static bool sums(int fd, const char *path, u32 from, u32 count) {
    struct stat st;
    if (!file_there(path, &st) || S_ISDIR(st.st_mode)) return refuse(fd, "no such file");
    u32 pieces = (u32)st.st_size / PIECE + ((u32)st.st_size % PIECE != 0);
    if (from > pieces) from = pieces;
    if (!count || count > pieces - from) count = pieces - from;
    int file = open(path, O_RDONLY);
    if (file < 0 || lseek(file, from * PIECE, SEEK_SET) != (off_t)(from * PIECE)) { if (file >= 0) close(file); return refuse(fd, "cannot read the file"); }
    char line[48];
    snprintf(line, sizeof(line), "OK %lu %lu\n", (unsigned long)st.st_size, count);
    bool ok = say(fd, line) && belt_start(file, belt_read);
    if (ok) {
        u8 out[32][48];
        u32 have = 0, left = count;
        show_progress("Reading", 0, count * PIECE, true);
        for (u32 i = 0;; i = (i + 1) % ROOMS) {
            cosema_wait(&belt.full);
            u32 n = belt.size[i];
            if (!n) break;
            if (left && ok) {
                Md5 sum;
                md5_start(&sum);
                md5_add(&sum, belt.room[i], n);
                md5_end(&sum, out[have]);
                memset(out[have] + 16, 0, 32);
                if (n == PIECE) memcpy(out[have] + 16, belt.room[i], 32);
                left--;
                if (++have == 32 || !left) { ok = send_all(fd, out, have * 48); have = 0; }
                show_progress("Reading", (count - left) * PIECE, count * PIECE, false);
                keys();
            }
            if (!ok || !left) belt.leave = true;
            cosema_signal(&belt.free);
        }
        belt_end();
        ok = ok && !left;
    }
    close(file);
    return ok;
}

// True when the connection can go on.
static bool send_part(int fd, const char *path, u32 from, u32 size) {
    char part[PATH_ROOM + 24];
    struct stat st;
    NAME(part, path, PART);
    u32 have = file_there(part, &st) && !S_ISDIR(st.st_mode) ? st.st_size : 0;
    if (from > size || from > have || (from % PIECE && from != size)) return refuse(fd, "there is not that much of it here");
    if (file_there(path, &st) && S_ISDIR(st.st_mode)) return refuse(fd, "there is a folder with that name");
    if (!room_for(have, size, 1024 * 1024)) return refuse(fd, no_room);
    int file = open(part, O_WRONLY | O_CREAT, 0666);
    if (file < 0) return refuse(fd, "no such folder, or the card refused the file");
    if (ftruncate(file, from) != 0 || lseek(file, from, SEEK_SET) != (off_t)from) { close(file); return refuse(fd, "the card refused the file"); }
    bool good, there = say(fd, "OK\n") && take(fd, file, from, size, &good);
    if (close(file) != 0) good = false;
    return there && (good ? say(fd, "OK\n") : refuse(fd, "the card is full or refused the file"));
}

static bool move_part(int fd, const char *path, bool over, u32 size) {
    char part[PATH_ROOM + 24];
    struct stat st;
    NAME(part, path, PART);
    if (!file_there(part, &st) || (u32)st.st_size != size) return refuse(fd, "the new file is not whole");
    const char *why = take_place(path, part, over);
    return why ? refuse(fd, why) : say_file(fd, path);
}

static int patch_fd;
static u32 patch_done, patch_next;
static void patch_progress(u32 bytes) {
    patch_done += bytes;
    if (frames < patch_next) return;
    patch_next = frames + 60;
    char text[40];
    snprintf(text, sizeof(text), "%lu KB", patch_done / 1024);
    state("Putting the changes in", text);
    snprintf(text, sizeof(text), "+ %lu\n", patch_done);
    // Whoever left does not stop it
    if (patch_fd >= 0 && !send_all(patch_fd, text, strlen(text))) patch_fd = -1;
}
static bool apply(int fd) {
    if (!patch_recover()) return refuse(fd, "an old change is still not whole");
    // Where the file is, before the patch is gone
    Patch p = {0};
    char path[PATH_ROOM + 8];
    int file = open(PATCH PART, O_RDONLY);
    if (file >= 0) { if (read(file, &p, sizeof(p)) != sizeof(p)) p.path[0] = 0; close(file); }
    p.path[PATH_ROOM - 1] = 0;
    NAME(path, "sd:", p.path);
    patch_fd = fd;
    patch_done = patch_next = 0;
    const char *why = patch_apply(patch_progress);
    if (patch_fd < 0) return false;
    return why ? refuse(fd, why) : say_file(fd, path);
}

static bool make_folder(int fd, char *path) {
    struct stat st;
    for (char *c = path + 4;; c++) { // after sd:/
        if (*c && *c != '/') continue;
        char was = *c;
        *c = 0;
        if (!file_there(path, &st) ? mkdir(path, 0777) != 0 : !S_ISDIR(st.st_mode)) return refuse(fd, "cannot make the folder");
        *c = was;
        if (!was) return say(fd, "OK\n");
    }
}

// The requests of version 3. False for a line that is none of them.
static bool any_file(int fd, const char *line, bool *ok) {
    unsigned long a = 0, b = 0;
    int at = 0;
    char how[8] = "", path[PATH_ROOM + 8] = "sd:";
    const char *verbs[] = {"STAT ", "SUM ", "SEND ", "MOVE ", "DROPPART ", "FOLDER "};
    u32 verb = 0;
    while (verb < 6 && strncmp(line, verbs[verb], strlen(verbs[verb]))) verb++;
    if (!strcmp(line, "APPLY")) { note("APPLY"); *ok = apply(fd); return true; }
    if (verb == 6) return false;
    if (verb == 1) sscanf(line, "SUM %lu %lu %n", &a, &b, &at);
    else if (verb == 2) sscanf(line, "SEND %lu %lu %n", &a, &b, &at);
    else if (verb == 3) sscanf(line, "MOVE %7s %lu %n", how, &b, &at);
    else at = strlen(verbs[verb]);
    if (!at || !good_path(line + at) || (verb == 3 && strcmp(how, "new") && strcmp(how, "over"))) { *ok = refuse(fd, "bad request or path"); return true; }
    // The patch comes with SEND, and with its name as it is here
    if ((verb == 3 || verb == 5 || (verb == 2 && strcmp(line + at, PATCH + 3))) && own_name(line + at)) { *ok = refuse(fd, "the lab keeps that name for itself"); return true; }
    strcpy(path + 3, line + at);
    old_back(path);
    if (verb) note("%.90s", line);
    if (verb == 0) *ok = say_file(fd, path);
    else if (verb == 1) *ok = sums(fd, path, a, b);
    else if (verb == 2) *ok = send_part(fd, path, a, b);
    else if (verb == 3) *ok = move_part(fd, path, !strcmp(how, "over"), b);
    else if (verb == 4) { strcat(path, PART); remove(path); *ok = say(fd, "OK\n"); }
    else *ok = make_folder(fd, path);
    return true;
}

#ifdef NDS_EMU
// What tests/lab-emu cannot do from outside:
//   TEST full KEEP LIE   -> takes all of the card but KEEP bytes; the lab then sees LIE more than there are
//   TEST empty           -> gives it back
//   TEST name OLD|NEW    -> gives a file another name
//   TEST start           -> what the lab does when it starts, for a card that a power cut left
static bool test(int fd, char *line) {
    static const char all[] = "sd:/lab/all-%d";
    char name[40], from[PATH_ROOM + 4] = "sd:", to[PATH_ROOM + 4] = "sd:";
    unsigned long keep, lie;
    struct statvfs card;
    bool good = true;
    if (sscanf(line, "TEST full %lu %lu", &keep, &lie) == 2) {
        for (int i = 0; i < 16 && good && statvfs("sd:/", &card) == 0; i++) {
            u64 left = (u64)card.f_bavail * card.f_frsize, take = left > keep + card.f_frsize ? left - keep - card.f_frsize : 0;
            if (take < card.f_frsize) break;
            snprintf(name, sizeof(name), all, i);
            int file = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            good = file >= 0 && lseek(file, take > 1u << 30 ? 1u << 30 : take, SEEK_SET) >= 0;
            if (file >= 0) close(file);
        }
        room_lie = lie;
    } else if (!strcmp(line, "TEST empty")) {
        room_lie = 0;
        for (int i = 0; i < 16; i++) { snprintf(name, sizeof(name), all, i); remove(name); }
    } else if (!strcmp(line, "TEST start")) { good = patch_recover(); swap_recover(); }
    else good = sscanf(line, "TEST name %255[^|]|%255[^\n]", from + 3, to + 3) == 2 && rename(from, to) == 0;
    if (!good || statvfs("sd:/", &card) != 0) return refuse(fd, "the test cannot do that");
    snprintf(name, sizeof(name), "OK %llu\n", (u64)card.f_bavail * card.f_frsize);
    return say(fd, name);
}
#endif

static void run(int fd, const char *path) {
    char disk[220];
    say(fd, "OK\n");
    shutdown(fd, SHUT_RDWR);
    close(fd);
    for (int i = 0; i < 30; i++) cothread_yield_irq(IRQ_VBLANK); // let the answer leave
    Wifi_DisconnectAP();
    for (int i = 0; i < 10; i++) cothread_yield_irq(IRQ_VBLANK);
    snprintf(disk, sizeof(disk), "sdmc:%s", path);
    restart(disk);
    give_up("could not restart");
}

static char ready_at[60];
static void serve(int fd) {
    char line[PATH_ROOM + 40], path[200], disk[210];
    while (state(ready_at, ""), read_line(fd, line, sizeof(line))) {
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
#ifdef NDS_EMU
        if (!strncmp(line, "TEST ", 5)) { if (!test(fd, line)) return; continue; }
#endif
        u32 start = frames;
        bool ok;
        if (any_file(fd, line, &ok)) {
            u32 took = (frames - start) / 6;
            if (took > 5) note(ok ? " done in %lu.%lu s" : " the computer went away (%lu.%lu s)", took / 10, took % 10);
            if (!ok) return;
            continue;
        }
        if (strlen(line) < 5 || sscanf(line + 4, "%199s %lu", path, &size) < 1 || strncmp(path, "/lab/", 5) || strstr(path, "..") ||
            (!strncmp(line, "PUT ", 4) && own_name(path))) {
            if (!say(fd, "NO bad request\n")) return;
            continue;
        }
        note("%.24s", line);
        snprintf(disk, sizeof(disk), "sd:%s", path);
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

static u32 up_at, bad_keys, ends; // at the last connection

// What the card said of the end, for lab.log. No name, password or address of the network.
static void remember_loss(void) {
    char text[90];
    u32 why = Wifi_GetStats(WSTAT_HW_1B3), bad = Wifi_GetStats(WSTAT_HW_1B4), s = (frames - up_at) / 60;
    if (Wifi_GetStats(WSTAT_HW_1B1) == ends) snprintf(text, sizeof(text), "Wi-Fi lost after %lu s: only the address, the radio is on", s);
    else snprintf(text, sizeof(text), "Wi-Fi lost after %lu s: card %lu, router %lu, channel %lu, bad keys %lu",
                  s, why & 255, why >> 8 & 255, why >> 16 & 255, bad - bad_keys);
    remember(text);
}

// DSWifi tries another access point by itself, and waits longer each time. When nothing holds for five
// minutes, what is left is to start the card and both processors again, as with no Wi-Fi at all.
static u32 loose, loose_since; // connections in a row that did not hold
static void restart_if_nothing_holds(void) {
    if (frames - up_at >= 60 * 60) loose = 0;
    if (!loose++) loose_since = frames;
    if (loose < 8 || frames - loose_since < 60 * 300) return;
    remember("Wi-Fi does not hold for 5 minutes: restarting the lab");
    restart("sdmc:/lab/lab.nds");
}

static void connect_wifi(u32 start) {
    static bool before;
    char text[60];
    while (1) {
        state("Connecting to Wi-Fi...", "");
        if (join()) break;
        note("no Wi-Fi, trying again");
        // What a new start fixes, trying again may not. A new lab on trial, which is lab-new.nds until it
        // answers, gives way to the one before it.
        struct stat st;
        if ((before || file_there("sd:/lab/lab-new.nds", &st)) && frames - start > 60 * 240) {
            remember("no Wi-Fi for 4 minutes: restarting the lab");
            restart("sdmc:/lab/lab.nds");
        }
    }
    struct in_addr ip = {.s_addr = Wifi_GetIP()}; // Wifi_GetIPInfo crashes on null outputs
    snprintf(text, sizeof(text), "Ready at %s", inet_ntoa(ip));
    strcpy(ready_at, text);
    state(text, "");
    if (before) {
        u32 took = (frames - start) / 60;
        seconds_lost += took;
        snprintf(text, sizeof(text), "Wi-Fi back after %lu s at %s", took, inet_ntoa(ip));
    }
    remember(text);
    up_at = frames;
    bad_keys = Wifi_GetStats(WSTAT_HW_1B4);
    ends = Wifi_GetStats(WSTAT_HW_1B1);
    before = true;
}

#ifdef NDS_EMU
static int open_listener(void) { return -1; }
static int next_client(int listener) {
    (void)listener;
    struct in_addr mask, dns[2];
    struct sockaddr_in there = {.sin_family = AF_INET, .sin_port = htons(EMU_PORT)};
    Wifi_GetIPInfo(&there.sin_addr, &mask, &dns[0], &dns[1]); // the router of its network is this computer
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&there, sizeof(there)) == 0) return fd;
    if (fd >= 0) close(fd);
    for (int i = 0; i < 20; i++) frame();
    return -1;
}
#else
static int next_client(int listener) { return accept(listener, NULL, NULL); }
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
    restart("sdmc:/lab/lab.nds");
    give_up("could not restart");
}
#endif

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
    setCpuClock(true);
    // 512 KB for the card's tables: with the library's 20 KB, a folder of 300 files is slow
    if (!fatInit(128, true)) give_up("no SD card");
    mkdir("sd:/lab", 0777);
    struct stat st;
    if (!patch_recover()) remember("a file is still half changed: see /lab/patch.bin");
    swap_recover();
    if (stat("sd:/lab/lab.log", &st) == 0 && st.st_size > 65536) remove("sd:/lab/lab.log");
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) give_up("Wi-Fi did not start");
    connect_wifi(frames);

    int listener = open_listener();
    while (1) {
        frame();
        if (dropped || wifi_lost(&watch)) {
            losses++;
            if (dropped || Wifi_GetIP()) remember(dropped ? "Wi-Fi dropped on request" : "Wi-Fi stopped answering");
            else remember_loss();
            if (!dropped) restart_if_nothing_holds();
            wifi_watch_end(&watch);
            if (listener >= 0) close(listener);
            dropped = false;
            u32 start = frames;
            Wifi_DisconnectAP();
            for (int i = 0; i < 60 || (Wifi_GetIP() && i < 600); i++) frame(); // the address goes when it is really off
            if (Wifi_GetIP()) remember("Wi-Fi does not let go");
            connect_wifi(start);
            listener = open_listener();
        }
        int fd = next_client(listener);
        if (fd < 0) continue;
        int on = 1;
        ioctl(fd, FIONBIO, (char *)&on);
        serve(fd);
        close(fd);
        state(ready_at, "");
    }
}
