// nds.Console.Emulated: the console for tests on this computer. Each nds_* call of the test goes to an
// emulated DS that runs sdk/runtime/arm9/console.c, which does it with the runtime games have.
// `blood-nds test` builds that ROM and says where things are in the environment.
#if __has_include("calls.inc") // not in sdk/nds/ itself: a game's .nds/nds has what blood-nds generates
#define _GNU_SOURCE
#include "emulator.h"
#include "pixels.h"

#include <pthread.h>
#include <unistd.h>

// A shareable service can run alongside ordinary console calls. Serialise the
// whole transaction, including any frames the core runs to produce its answer.
static pthread_mutex_t console_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_console(void) { pthread_mutex_lock(&console_lock); }
static void unlock_console(void) { pthread_mutex_unlock(&console_lock); }

static uint32_t queue[CALL_WORDS], words; // calls that wait until one has an answer
static CallBox *calls;

static _Noreturn void give_up(const char *why) {
    fprintf(stderr, "nds.Console.Emulated: %s\n", why);
    if (box) { console_off(); remove_folder(folder); }
    abort();
}
static void game_said(const char *line) { fprintf(stderr, "%s\n", line); }
static void keep_shot(int number) {
    const char *shots_folder = getenv("NDS_TEST_SHOTS");
    char path[1024];
    snprintf(path, sizeof path, "%s/%d-%d.png", shots_folder ? shots_folder : ".", (int)getpid(), number);
    if (save_screen(path)) fprintf(stderr, "saved %s\n", path);
}

static void send_calls(void) {
    if (!calls) give_up("the console is off");
    if (!words) return;
    memcpy(calls->queue, queue, words * sizeof *queue);
    calls->words = words;
    words = 0;
    calls->go = 1;
    for (int waited = 0; calls->go; waited++) {
        run_frame();
        frame++;
        answer();
        if (box->state == EMU_CRASHED) give_up("the console crashed, as the line above says");
        if (waited > 3600) give_up("the console has been busy with one call for a minute");
    }
}
// Counts the calls. Until the next one the screens stand still, so reading another point needs no frames.
static uint64_t turn, picture; // picture: the turn whose screens are settled, 0 is none
static bool seen[2][192][256]; // the points read from it: the same one again waits for a new picture
static void begin(uint32_t call) {
    turn++;
    if (words > CALL_WORDS / 2) send_calls();
    queue[words++] = call;
}
static void put(uint32_t word) {
    if (words >= CALL_WORDS) give_up("a call takes more than 256 KB");
    queue[words++] = word;
}
static void put_float(float value) { uint32_t w; memcpy(&w, &value, sizeof w); put(w); }
static void put_list(const void *list, size_t count, size_t each) {
    size_t bytes = count * each, room = (size_t)(CALL_WORDS - words) * 4;
    if (bytes + 8 > room) give_up("a call takes more than 256 KB");
    put(count);
    if (bytes) memcpy(queue + words, list, bytes);
    words += (bytes + 3) / 4;
}
static uint64_t finish(void *list, size_t bytes) {
    send_calls();
    if (bytes) memcpy(list, calls->out, bytes);
    return calls->answer;
}
// For calls that answer how much of the list they filled: the rest of it stays as it was.
static uint64_t finish_filled(void *list, size_t count, size_t each) {
    send_calls();
    // Signed failures from nds_fs_read arrive sign-extended in the unsigned answer.
    size_t filled = calls->answer <= count ? calls->answer : 0;
    if (filled) memcpy(list, calls->out, filled * each);
    return calls->answer;
}
// What a list may hold: the DS has room for this much, and says how much it filled.
static uint32_t room_for(size_t count, size_t each) { return count * each > sizeof calls->out ? sizeof calls->out / each : count; }

#include "calls.inc" // generated from nds.Shim by tools/build/calls.blood

uint32_t nds_emu_pixel(uint32_t screen, uint32_t x, uint32_t y) {
    bool inside = screen < 2 && x < 256 && y < 192;
    lock_console();
    bool still = inside && picture && picture == turn && !seen[screen][y][x];
    uint32_t color = still ? color_at(screen, x, y) : 0;
    if (still) seen[screen][y][x] = true;
    uint64_t before = turn;
    unlock_console();
    if (still) return color;
    color = send_nds_emu_pixel(screen, x, y);
    lock_console();
    if (inside && turn == before + 1) { // no other thread has called since
        picture = turn;
        memset(seen, 0, sizeof seen);
        seen[screen][y][x] = true;
    }
    unlock_console();
    return color;
}

// They came back with the last frame.
uint32_t nds_pressed(void) {
    lock_console();
    uint32_t keys = calls ? calls->pressed : 0;
    unlock_console();
    return keys;
}
uint32_t nds_touch(void) {
    lock_console();
    uint32_t touch = calls ? calls->touch : 0;
    unlock_console();
    return touch;
}

// Neither list leaves this computer.
void nds_paste(const uint16_t *from, size_t count, int32_t wide, int32_t cx, int32_t cy, int32_t w, int32_t h,
               uint16_t *to, size_t to_count, int32_t to_wide, int32_t x, int32_t y) {
    Paste p;
    if (paste_clip(&p, from, count, wide, cx, cy, w, h, to, to_count, to_wide, x, y)) paste_rows(&p);
}
// A sheet can be bigger than a call, so only what shows goes to the console, which fits.
void nds_canvas_paste(uint32_t screen, const uint16_t *from, size_t count, int32_t wide, int32_t cx, int32_t cy, int32_t w, int32_t h, int32_t x, int32_t y) {
    static uint16_t shows[256 * 192];
    Paste p;
    if (!paste_clip(&p, from, count, wide, cx, cy, w, h, shows, 256 * 192, 256, x, y)) return;
    for (int32_t row = 0; row < p.h; row++) memcpy(shows + row * p.w, p.from + (size_t)row * wide, p.w * sizeof *shows);
    send_nds_canvas_paste(screen, shows, (size_t)p.w * p.h, p.w, 0, 0, p.w, p.h, p.x, p.y);
}

uint32_t nds_emu_on(void) {
    lock_console();
    static char path[1024], temporary[1024];
    const char *emulator = getenv("NDS_TEST_EMU"), *rom_path = getenv("NDS_TEST_CONSOLE"), *cards = getenv("NDS_TEST_CARDS");
    if (!emulator || !rom_path || !cards) give_up("run this test with `blood-nds test`, which builds the ROM it needs");
    if (box) give_up("one test cannot have two at a time");
    verbose = getenv("NDS_EMU_VERBOSE") != NULL;
    // The core prints to standard output, where nobody wants it.
    if (!verbose && !freopen("/dev/null", "w", stdout)) give_up("no /dev/null");
    snprintf(path, sizeof path, "%s/lib/melondsds_libretro.so", emulator);
    snprintf(temporary, sizeof temporary, "%s/XXXXXX", cards); // blood-nds removes what a failed test leaves
    if (!(folder = mkdtemp(temporary))) give_up("no temporary folder");
    const char *problem = console_on(path, rom_path);
    if (problem) { box = NULL; remove_folder(folder); give_up(problem); }
    words = picture = 0;
    for (int i = 0; i < 600 && !box->calls; i++) run_frame();
    if (!box->calls) give_up("the console ROM did not start");
    calls = (CallBox *)(memory + (box->calls & 0x3FFFFF));
    unlock_console();
    return 1;
}
void nds_emu_off(void) {
    lock_console();
    send_calls();
    console_off();
    remove_folder(folder);
    calls = NULL;
    unlock_console();
}
#endif
