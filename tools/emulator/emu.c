// nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT] : run a ROM as fast as this computer can, without a window.
// nds-emu ROM OUTDIR SECONDS live CARD : run it at a real DS's pace, with today's date, the internet and a
// copy of the folder CARD as its SD card. Standard input plays: the lines of a script without their FRAME.
//
// nds-emu ROM OUTDIR SECONDS replay CARD [EXTRA] : the controller starts each frame with .go N.
// The game's log goes to standard output and its screens to OUTDIR. SECONDS is time on the console.
// Exits 0 when the game returned 0 or was still showing frames at the end of SECONDS, 1 when it
// crashed, hung or returned something else, 2 when it could not start and 3 when a TEST ran out of time.
#define _GNU_SOURCE
#include "emulator.h"

#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RATE 59.8261
#define HUNG 300 // frames of the console without one from the game

static const char *out;
static FILE *log_file;
static int said; // standard output, which the core would also print to

// Leave the core and remove its private card outside the signal handler.
static volatile sig_atomic_t stopped;
static void stop(int sig) { stopped = sig; }

// SECONDS counts frames. A core stuck inside a single call needs a clock outside the DS.
// Give the ordinary cleanup path a chance, then let the next alarm kill a wedged core.
static volatile sig_atomic_t starting = 1, waiting_for_input, waiting_for_card;
static void timeout(int sig) {
    stopped = sig;
    alarm(2);
    static const char start[] = "nds-emu: timed out waiting for the console to start\n";
    static const char next[] = "nds-emu: timed out waiting for the next frame\n";
    static const char input[] = "nds-emu: timed out waiting for the controller to acknowledge the frame\n";
    static const char card[] = "nds-emu: timed out waiting for another process to make the replay card\n";
    ssize_t unused = waiting_for_card ? write(2, card, sizeof card - 1) :
        starting ? write(2, start, sizeof start - 1) :
        waiting_for_input ? write(2, input, sizeof input - 1) : write(2, next, sizeof next - 1);
    (void)unused;
}
static unsigned seconds(const char *name, unsigned fallback) {
    const char *s = getenv(name);
    if (!s) return fallback;
    char *end;
    long n = strtol(s, &end, 10);
    return !*end && n > 0 && n <= 86400 ? (unsigned)n : 0;
}
static unsigned card_queue;

static void hear_line(const char *line);
static void game_said(const char *line) {
    hear_line(line);
    if (dprintf(said, "%s\n", line) < 0 && errno == EPIPE) stopped = SIGPIPE; // nobody reads any more
    if (log_file) fprintf(log_file, "%s\n", line);
}
static void save_as(const char *kind, int number) {
    char path[1024];
    if (number < 0) snprintf(path, sizeof path, "%s/%s.png", out, kind);
    else snprintf(path, sizeof path, "%s/%s-%d.png", out, kind, number);
    save_screen(path);
}
static void keep_shot(int number) { save_as("shot", number); }

// ---- scripts ----

#include "play.h"
static PlayStep steps[1024];
static Play play = {.steps = steps, .room = 1024};
static bool net_off; // `net off`, until `net on`

static bool read_script(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "nds-emu: cannot read %s\n", path); return false; }
    char line[256];
    const char *wrong = NULL;
    for (int n = 1; !wrong && fgets(line, sizeof line, f); n++)
        if ((wrong = play_read(&play, line))) fprintf(stderr, "nds-emu: %s:%d: %s\n", path, n, wrong);
    fclose(f);
    return !wrong;
}

static void hear_line(const char *line) { play_said(&play, line, frame); }

static PlayNow now;
static int play_script(void) {
    int what = play_now(&play, frame, &now);
    held = now.keys;
    touching = now.x >= 0;
    if (touching) { touch_x = now.x; touch_y = now.y; }
    bool off = net_off || now.offline;
    if (off != cut) { cut = off; news = true; }
    return what;
}

// ---- live and replay ----

// A controller that needs a server runs it and the emulator in a network namespace
// of their own. On an ordinary network a replay must not reach the internet.
static bool loopback_only(void) {
    struct ifaddrs *all;
    if (getifaddrs(&all)) return false;
    bool local = true;
    for (struct ifaddrs *it = all; it; it = it->ifa_next)
        if (!(it->ifa_flags & IFF_LOOPBACK)) local = false;
    freeifaddrs(all);
    return local;
}

// In replay, the controller sees all of frame N-1 before choosing the input and local replies
// for N. Only its acknowledgment can advance the clock, even if it has no buttons to press.
static bool hear_steps(void) {
    static char line[256];
    static size_t length;
    char go[32];
    if (replay) {
        if (dprintf(said, ".frame %d\n", frame) < 0) return false;
        snprintf(go, sizeof go, ".go %d", frame);
    }
    struct pollfd input = {.events = POLLIN};
    while (!stopped) {
        char c;
        if (poll(&input, 1, replay ? -1 : 0) != 1 || read(0, &c, 1) != 1) return !replay;
        if (c != '\n') {
            if (length < sizeof line - 1) line[length++] = c;
            else if (replay) return false;
            continue;
        }
        line[length] = 0;
        length = 0;
        if (line[strspn(line, " \t\r")] == 0) continue;
        if (replay && !strcmp(line, go)) return true;
        if (!strcmp(line, "net off") || !strcmp(line, "net on")) { net_off = line[5] == 'f'; continue; }
        int kept = 0;
        for (int i = 0; i < play.count; i++) if (steps[i].to >= frame) steps[kept++] = steps[i];
        play.count = kept;
        PlayStep s = {.x = -1, .from = frame};
        if (play.count < play.room && play_read_step(line, &s)) steps[play.count++] = s;
        else if (replay) return false;
        else fprintf(stderr, "nds-emu: want KEY FRAMES, touch X Y FRAMES, offline FRAMES, shot, net off or net on, not: %s\n", line);
    }
    return !replay;
}

// Wait until this frame's moment. A computer that fell behind does not run after the lost time.
static double speed = 1; // times a console's
static void keep_pace(void) {
    static struct timespec next;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double late = (now.tv_sec - next.tv_sec) + (now.tv_nsec - next.tv_nsec) / 1e9;
    if (late > 0.25) next = now;
    next.tv_nsec += (long)(1e9 / RATE / speed);
    if (next.tv_nsec >= 1000000000) { next.tv_nsec -= 1000000000; next.tv_sec++; }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
}

// A live card is always a fresh copy. During replay the core also imports the extra
// files into the private image; they may add to a directory but never replace a file.
static const char *card_from, *card_to;
static bool copy_file(const char *from, const char *to, off_t left) {
    int in = open(from, O_RDONLY);
    if (in < 0) return false;
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (out < 0) { close(in); return false; }
    while (!stopped && left > 0) {
        ssize_t n = copy_file_range(in, NULL, out, NULL, left, 0);
        if (n < 0) { // not every pair of file systems can
            char part[65536];
            n = read(in, part, sizeof part);
            if (n > 0 && write(out, part, n) != n) break;
        }
        if (n <= 0) break;
        left -= n;
    }
    close(in);
    return close(out) == 0 && left == 0;
}
static int copy_one(const char *path, const struct stat *s, int kind, struct FTW *at) {
    (void)at;
    char to[PATH_MAX];
    if (snprintf(to, sizeof to, "%s%s", card_to, path + strlen(card_from)) >= (int)sizeof to) return 1;
    if (kind == FTW_D) return mkdir(to, 0700) && errno != EEXIST;
    if (kind != FTW_F || !S_ISREG(s->st_mode)) return 1;
    return !copy_file(path, to, s->st_size);
}
static bool copy_tree(const char *from, const char *to) {
    card_from = from;
    card_to = to;
    return nftw(from, copy_one, 8, 0) == 0;
}
static bool card_path(char *path, const char *base) {
    if (snprintf(path, PATH_MAX, "%s/melonDS DS", base) >= PATH_MAX || mkdir(path, 0700)) return false;
    return snprintf(path, PATH_MAX, "%s/melonDS DS/%s_sd_card", base, dsi ? "dsi" : "dldi") < PATH_MAX;
}

#include "card.h"

static int fail(const char *why) { fprintf(stderr, "nds-emu: %s\n", why); return 2; }

int main(int argc, char **argv) {
    if (argc < 4) return fail("usage: nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT], live CARD or replay CARD");
    out = argv[2];
    verbose = getenv("NDS_EMU_VERBOSE") != NULL;
    said = dup(1);
    signal(SIGPIPE, SIG_IGN); // see game_said; and the emulated network writes to connections that the other side has closed
    if (!verbose && !freopen("/dev/null", "w", stdout)) return fail("no /dev/null");
    int limit = (int)(atof(argv[3]) * RATE);
    live = argc > 5 && !strcmp(argv[4], "live");
    replay = argc > 4 && !strcmp(argv[4], "replay");
    if (replay && argc != 6 && argc != 7) return fail("replay needs a card folder and optionally an extra folder");
    bool controlled = live || replay;
    const char *pace = getenv("NDS_EMU_PACE");
    bool paced = live || (pace && (!replay || !strcmp(pace, "1")));
    if (live && pace && !((speed = atof(pace)) >= 1 && speed <= 100)) return fail("in live, NDS_EMU_PACE is how many times faster than a console, from 1 to 100");
    bool testing = argc > 4 && !controlled && strcmp(argv[4], "-");
    if (argc > 5 && !controlled && !read_script(argv[5])) return 2;
    char path[1024];
    snprintf(path, sizeof path, "%s/out.log", out);
    log_file = fopen(path, "w");
    if (!log_file) return fail("cannot write to OUTDIR");
    struct sigaction action = {.sa_handler = stop};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) || sigaction(SIGINT, &action, NULL) ||
        sigaction(SIGHUP, &action, NULL))
        return fail("cannot install signal handlers");
    unsigned startup = seconds("NDS_EMU_START_TIMEOUT", 300);
    if (replay) card_queue = seconds("NDS_EMU_QUEUE_TIMEOUT", 300);
    unsigned progress = seconds("NDS_EMU_PROGRESS_TIMEOUT", 30);
    if (!startup || !progress || (replay && !card_queue)) return fail("timeouts are whole seconds from 1 to 86400");
    action.sa_handler = timeout;
    action.sa_flags = SA_RESETHAND;
    if (sigaction(SIGALRM, &action, NULL)) return fail("cannot install the watchdog");
    alarm(startup);
    // A supervisor can then remove this card even if the core dies before console_off().
    const char *tmp = getenv("NDS_EMU_TMPDIR");
    char card[4096];
    if (snprintf(card, sizeof card, "%s/nds-emu-XXXXXX", tmp ? tmp : "/tmp") >= (int)sizeof card)
        return fail("path for the temporary card is too long");
    folder = mkdtemp(card);
    if (!folder) return fail("no temporary folder");

    if (controlled) {
        if (replay) replay_network = loopback_only();
        FILE *f = fopen(argv[1], "rb");
        dsi = f && !fseek(f, 0x12, SEEK_SET) && fgetc(f) == 3; // it has another slot
        if (f) fclose(f);
        char slot[PATH_MAX];
        if (!card_path(slot, folder) || stopped ||
            !(replay ? replay_card(argv[1], argv[5], argc == 7 ? argv[6] : NULL, slot) : copy_tree(argv[5], slot))) {
            remove_folder(folder);
            return stopped ? 128 + stopped : fail("cannot copy the folder of the SD card");
        }
    }
    const char *problem = console_on(NDS_EMU_CORE, argv[1]);
    if (problem) { remove_folder(folder); return fail(problem); }
    if (replay && !opened_image) {
        console_off();
        remove_folder(folder);
        return fail("the core did not open the private replay card");
    }
    if (testing) box->test = atoi(argv[4]);

    starting = 0;
    uint32_t shown = 0;
    int last = 0, what = PLAY_ON;
    bool lost = false, disconnected = false;
    while (!stopped && frame < limit && box->state == EMU_RUNNING) {
        alarm(progress);
        if (paced) keep_pace();
        if (controlled) {
            waiting_for_input = replay;
            if (!hear_steps()) { disconnected = true; break; }
            waiting_for_input = 0;
        }
        if ((what = play_script()) != PLAY_ON) break;
        run_frame();
        if ((lost = box_lost())) break;
        answer();
        if (box->frames != shown) { shown = box->frames; last = frame; }
        if (now.shot) {
            save_as("frame", frame);
            if (controlled) dprintf(said, "saved frame-%d.png\n", frame);
        }
        frame++;
    }
    int state = box->state, code = box->code;
    if (state != EMU_RUNNING) for (int i = 0; i < 3; i++) run_frame(); // let the last picture show
    if (!stopped && !disconnected) save_as("end", -1);
    console_off();
    if (replay) munmap(image, capacity);
    remove_folder(folder);
    fclose(log_file);
    alarm(0);
    if (stopped) return 128 + stopped;
    if (disconnected) { fprintf(stderr, "nds-emu: expected input and .go %d from the replay controller\n", frame); return 1; }
    fprintf(stderr, "%.1f s on the DS, %u frames shown in %d\n", frame / RATE, shown, frame);
    if (lost) { fprintf(stderr, "crashed: the game wrote over the runtime's memory, as endless recursion does\n"); return 1; }
    if (state == EMU_CRASHED || (state == EMU_ENDED && code)) return 1;
    if (what == PLAY_RESET) return 0;
    if (what == PLAY_LIMIT) { fprintf(stderr, "over the script's limit of %d s\n", play.limit); return 1; }
    if (what == PLAY_LATE) { fprintf(stderr, "%d s without \"%s\"\n", play.wait[play.part].seconds, play.wait[play.part].line); return 1; }
    // Without a wait, a script may have more than SECONDS or the game let it play
    if (play.waits && !play_all_given(&play)) { fprintf(stderr, "ended before the script\n"); return 1; }
    if (state == EMU_ENDED) return 0;
    if (testing) { fprintf(stderr, "ran out of time\n"); return 3; }
    if (frame - last > HUNG) { fprintf(stderr, "hung: no frame since second %.1f\n", last / RATE); return 1; }
    return 0;
}
