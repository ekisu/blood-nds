// nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT] : run a ROM as fast as this computer can, without a window.
//
// The game's log goes to standard output and its screens to OUTDIR. SECONDS is time on the console.
// Exits 0 when the game returned 0 or was still showing frames at the end of SECONDS, 1 when it
// crashed, hung or returned something else, 2 when it could not start and 3 when a TEST ran out of time.
#define _GNU_SOURCE
#include "emulator.h"

#include <signal.h>
#include <strings.h>
#include <unistd.h>

#define RATE 59.8261
#define HUNG 300 // frames of the console without one from the game

static const char *out;
static FILE *log_file;
static int said; // standard output, which the core would also print to

static void begin_steps(const char *line);
static void game_said(const char *line) {
    begin_steps(line);
    dprintf(said, "%s\n", line);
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

static const char *const key_names[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
typedef struct { int from, to, length, x, y; uint32_t keys; bool shot, offline; char after[64]; } Step;
static Step steps[1024];
static int step_count;

// A script has one step per line: `FRAME KEY FRAMES`, `FRAME touch X Y FRAMES`,
// `FRAME offline FRAMES`, when nothing on the network answers, or `FRAME shot`. Instead of the frame,
// `"WORDS"` waits for the game to write that line in its log, each time it does.
static bool read_script(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "nds-emu: cannot read %s\n", path); return false; }
    char line[256], what[16];
    for (int n = 1; fgets(line, sizeof line, f); n++) {
        line[strcspn(line, "#\n")] = 0;
        Step s = {.x = -1};
        int at = 0, length = 0;
        if (line[strspn(line, " \t\r")] == 0) continue;
        bool good = step_count < 1024;
        if (sscanf(line, " \"%63[^\"]\" %15s %n", s.after, what, &at) == 2) s.from = -1;
        else good = good && sscanf(line, "%d %15s %n", &s.from, what, &at) == 2;
        if (good && !strcasecmp(what, "shot")) s.shot = true;
        else if (good && !strcasecmp(what, "touch"))
            good = sscanf(line + at, "%d %d %d", &s.x, &s.y, &length) == 3 && s.x >= 0 && s.x < 256 && s.y >= 0 && s.y < 192;
        else if (good) {
            good = sscanf(line + at, "%d", &length) == 1;
            for (int i = 0; i < 12; i++) if (!strcasecmp(what, key_names[i])) s.keys = 1u << i;
            s.offline = !strcasecmp(what, "offline");
            good = good && (s.keys || s.offline);
        }
        if (!good) { fprintf(stderr, "nds-emu: %s:%d: want FRAME KEY FRAMES, FRAME touch X Y FRAMES, FRAME offline FRAMES or FRAME shot\n", path, n); fclose(f); return false; }
        s.to = s.after[0] ? s.from : s.from + length; // one that waits has not begun
        s.length = length;
        steps[step_count++] = s;
    }
    fclose(f);
    return true;
}

static void begin_steps(const char *line) {
    for (int i = 0; i < step_count; i++) {
        Step *s = &steps[i];
        if (s->after[0] && !strcmp(s->after, line)) s->to = (s->from = frame + 1) + s->length;
    }
}

static void play_script(void) {
    held = 0;
    touching = offline = false;
    for (int i = 0; i < step_count; i++) {
        const Step *s = &steps[i];
        if (frame < s->from || frame >= s->to) continue;
        held |= s->keys;
        offline |= s->offline;
        if (s->x >= 0) { touching = true; touch_x = s->x; touch_y = s->y; }
    }
}

static int fail(const char *why) { fprintf(stderr, "nds-emu: %s\n", why); return 2; }

int main(int argc, char **argv) {
    if (argc < 4) return fail("usage: nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT]");
    out = argv[2];
    verbose = getenv("NDS_EMU_VERBOSE") != NULL;
    said = dup(1);
    signal(SIGPIPE, SIG_IGN); // the emulated network writes to connections that the other side has closed
    if (!verbose && !freopen("/dev/null", "w", stdout)) return fail("no /dev/null");
    int limit = (int)(atof(argv[3]) * RATE);
    bool testing = argc > 4 && strcmp(argv[4], "-");
    if (argc > 5 && !read_script(argv[5])) return 2;
    char path[1024];
    snprintf(path, sizeof path, "%s/out.log", out);
    log_file = fopen(path, "w");
    if (!log_file) return fail("cannot write to OUTDIR");
    char card[] = "/tmp/nds-emu-XXXXXX";
    folder = mkdtemp(card);
    if (!folder) return fail("no temporary folder");

    const char *problem = console_on(NDS_EMU_CORE, argv[1]);
    if (problem) { remove_folder(folder); return fail(problem); }
    if (testing) box->test = atoi(argv[4]);

    uint32_t shown = 0;
    int last = 0;
    while (frame < limit && box->state == EMU_RUNNING) {
        if (step_count) play_script();
        run_frame();
        answer();
        if (box->frames != shown) { shown = box->frames; last = frame; }
        for (int i = 0; i < step_count; i++)
            if (steps[i].shot && steps[i].from == frame) save_as("frame", frame);
        frame++;
    }
    int state = box->state, code = box->code;
    if (state != EMU_RUNNING) for (int i = 0; i < 3; i++) run_frame(); // let the last picture show
    save_as("end", -1);
    console_off();
    remove_folder(folder);
    fclose(log_file);
    fprintf(stderr, "%.1f s on the DS, %u frames shown in %d\n", frame / RATE, shown, frame);
    if (state == EMU_ENDED) return code ? 1 : 0;
    if (state == EMU_CRASHED) return 1;
    if (testing) { fprintf(stderr, "ran out of time\n"); return 3; }
    if (frame - last > HUNG) { fprintf(stderr, "hung: no frame since second %.1f\n", last / RATE); return 1; }
    return 0;
}
