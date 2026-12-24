// nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT] : run a ROM as fast as this computer can, without a window.
//
// The console is melonDS DS, a libretro core: a library that runs one frame per call. The game's log
// goes to standard output and its screens to OUTDIR as .ppm. SECONDS is time on the console.
// Exits 0 when the game returned 0 or was still showing frames at the end of SECONDS, 1 when it
// crashed, hung or returned something else, 2 when it could not start and 3 when a TEST ran out of time.
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "emu.h"

#define RATE 59.8261
#define HUNG 300 // frames of the console without one from the game

static const char *out;
static FILE *log_file;
static int said; // standard output, which the core would also print to
static bool verbose;
static int frame;

// ---- the core's settings ----

// The same console every time: fixed clock and interpreter, so two runs give the same frames.
static const char *const options[][2] = {
    {"melonds_console_mode", "ds"}, {"melonds_sysfile_mode", "builtin"}, {"melonds_boot_mode", "direct"},
    {"melonds_jit_enable", "disabled"}, {"melonds_render_mode", "software"}, {"melonds_threaded_renderer", "disabled"},
    {"melonds_show_cursor", "disabled"}, {"melonds_touch_mode", "touch"}, {"melonds_screen_layout1", "top-bottom"},
    {"melonds_number_of_screen_layouts", "1"}, {"melonds_screen_gap", "0"},
    {"melonds_homebrew_sdcard", "enabled"}, {"melonds_homebrew_sync_sdcard_to_host", "disabled"},
    {"melonds_start_time_mode", "absolute"}, {"melonds_start_time_absolute_year", "2026"},
    {"melonds_start_time_absolute_month", "1"}, {"melonds_start_time_absolute_day", "1"},
    {"melonds_start_time_absolute_hour", "12"}, {"melonds_start_time_absolute_minute", "0"},
    {"melonds_start_time_absolute_second", "0"},
};

// ---- controls ----

static uint32_t held; // the DS's key bits
static bool touching;
static int touch_x, touch_y;
// libretro's joypad button for each DS key: A B Select Start Right Left Up Down R L X Y
static const int pad[12] = {8, 0, 2, 3, 7, 6, 4, 5, 11, 10, 9, 1};
static const char *const key_names[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};

typedef struct { int from, to, x, y; uint32_t keys; bool shot; } Step;
static Step steps[1024];
static int step_count;

// A script has one step per line: `FRAME KEY FRAMES`, `FRAME touch X Y FRAMES` or `FRAME shot`.
static bool read_script(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "nds-emu: cannot read %s\n", path); return false; }
    char line[256], what[16];
    for (int n = 1; fgets(line, sizeof line, f); n++) {
        line[strcspn(line, "#\n")] = 0;
        Step s = {.x = -1};
        int at = 0, length = 0;
        if (line[strspn(line, " \t\r")] == 0) continue;
        bool good = sscanf(line, "%d %15s %n", &s.from, what, &at) == 2 && step_count < 1024;
        if (good && !strcasecmp(what, "shot")) s.shot = true;
        else if (good && !strcasecmp(what, "touch"))
            good = sscanf(line + at, "%d %d %d", &s.x, &s.y, &length) == 3 && s.x >= 0 && s.x < 256 && s.y >= 0 && s.y < 192;
        else if (good) {
            good = sscanf(line + at, "%d", &length) == 1;
            for (int i = 0; i < 12; i++) if (!strcasecmp(what, key_names[i])) s.keys = 1u << i;
            good = good && s.keys;
        }
        if (!good) { fprintf(stderr, "nds-emu: %s:%d: want FRAME KEY FRAMES, FRAME touch X Y FRAMES or FRAME shot\n", path, n); fclose(f); return false; }
        s.to = s.from + length;
        steps[step_count++] = s;
    }
    fclose(f);
    return true;
}

static void play_script(void) {
    held = 0;
    touching = false;
    for (int i = 0; i < step_count; i++) {
        const Step *s = &steps[i];
        if (frame < s->from || frame >= s->to) continue;
        held |= s->keys;
        if (s->x >= 0) { touching = true; touch_x = s->x; touch_y = s->y; }
    }
}

// ---- what the core calls ----

static const uint8_t *pixels;
static unsigned width, height;
static size_t pitch;

static void on_log(int level, const char *format, ...) {
    (void)level;
    char text[4096];
    va_list v;
    va_start(v, format);
    vsnprintf(text, sizeof text, format, v);
    va_end(v);
    if (verbose) fprintf(stderr, "%s%s", text, strchr(text, '\n') ? "" : "\n");
    char *line = strstr(text, "nds> "); // the runtime puts this before the game's own
    if (!line) return;
    line += 5;
    line[strcspn(line, "\n")] = 0;
    dprintf(said, "%s\n", line);
    if (log_file) fprintf(log_file, "%s\n", line);
}

typedef struct { const char *key, *value; } Variable;
static bool on_environment(unsigned what, void *data) {
    switch (what & 0xFFFF) {
    case 3: *(bool *)data = true; return true; // may repeat a frame
    case 9: case 31: *(const char **)data = out; return true; // its folders
    case 10: return *(int *)data == 1; // XRGB8888
    case 15: {
        Variable *v = data;
        v->value = NULL;
        for (size_t i = 0; i < sizeof options / sizeof *options; i++)
            if (!strcmp(options[i][0], v->key)) v->value = options[i][1];
        return v->value != NULL;
    }
    case 17: *(bool *)data = false; return true;
    case 27: *(void **)data = (void *)on_log; return true;
    case 52: *(unsigned *)data = 0; return true;
    case 11: case 16: case 18: case 32: case 37: return true;
    }
    return false;
}
static void on_video(const void *data, unsigned w, unsigned h, size_t p) {
    if (data) { pixels = data; width = w; height = h; pitch = p; }
}
static void on_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t on_samples(const int16_t *data, size_t n) { (void)data; return n; }
static void on_poll(void) {}
static int16_t on_input(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port || index) return 0;
    if ((device & 255) == 1) {
        int mask = 0;
        for (int i = 0; i < 12; i++) if (held >> i & 1) mask |= 1 << pad[i];
        return id == 256 ? mask : mask >> id & 1;
    }
    if ((device & 255) == 6 && touching) {
        // From -32767 to 32767 over both screens; the bottom one is the lower half.
        if (id == 0) return (touch_x * 2 + 1 - 256) * 32767 / 256;
        if (id == 1) return ((touch_y + 192) * 2 + 1 - 384) * 32767 / 384;
        return id == 2 || id == 3;
    }
    return 0;
}

// ---- screens ----

static void save_screen(const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", out, name);
    FILE *f = pixels ? fopen(path, "wb") : NULL;
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", width, height);
    for (unsigned y = 0; y < height; y++)
        for (unsigned x = 0; x < width; x++) {
            const uint8_t *p = pixels + y * pitch + x * 4;
            fputc(p[2], f); fputc(p[1], f); fputc(p[0], f);
        }
    fclose(f);
}
static uint32_t color_at(uint32_t screen, uint32_t x, uint32_t y) {
    if (!screen) y += 192; // the top screen comes first
    if (!pixels || x >= width || y >= height) return 0;
    const uint8_t *p = pixels + y * pitch + x * 4;
    return p[2] >> 3 | (p[1] >> 3) << 5 | (p[0] >> 3) << 10;
}

// ---- the game's requests ----

static int shots;
static void answer(EmuBox *box) {
    static int waited;
    if (!box->ask) { waited = 0; return; }
    if (box->ask == EMU_HOLD) {
        held = box->a;
        touching = box->b >> 16 & 1;
        touch_x = box->b & 255;
        touch_y = box->b >> 8 & 255;
    }
    // Two whole frames: what the game drew is on the screen, and what it holds has reached it.
    if (++waited < 3) return;
    waited = 0;
    if (box->ask == EMU_PIXEL) box->answer = color_at(box->a, box->b, box->c);
    if (box->ask == EMU_SHOT) {
        char name[32];
        snprintf(name, sizeof name, "shot-%d", ++shots);
        save_screen(name);
        box->answer = shots;
    }
    box->ask = 0;
}

static EmuBox *find_box(uint8_t *memory, size_t size) {
    static const uint32_t magic[4] = EMU_MAGIC;
    for (size_t at = 0; memory && at + sizeof(EmuBox) <= size; at += 4)
        if (!memcmp(memory + at, magic, sizeof magic)) return (EmuBox *)(memory + at);
    return NULL;
}

typedef struct { const char *path; const void *data; size_t size; const char *meta; } Game;

static int fail(const char *why) { fprintf(stderr, "nds-emu: %s\n", why); return 2; }

int main(int argc, char **argv) {
    if (argc < 4) return fail("usage: nds-emu ROM OUTDIR SECONDS [TEST|-] [SCRIPT]");
    out = argv[2];
    verbose = getenv("NDS_EMU_VERBOSE") != NULL;
    said = dup(1);
    if (!verbose && !freopen("/dev/null", "w", stdout)) return fail("no /dev/null");
    int limit = (int)(atof(argv[3]) * RATE);
    bool testing = argc > 4 && strcmp(argv[4], "-");
    if (argc > 5 && !read_script(argv[5])) return 2;
    char path[1024];
    snprintf(path, sizeof path, "%s/out.log", out);
    log_file = fopen(path, "w");
    if (!log_file) return fail("cannot write to OUTDIR");

    void *core = dlopen(NDS_EMU_CORE, RTLD_NOW);
    if (!core) return fail(dlerror());
#define CORE(result, name, ...) \
    result (*name)(__VA_ARGS__) = (result (*)(__VA_ARGS__))dlsym(core, "retro_" #name); \
    if (!name) return fail("the core lacks retro_" #name)
    CORE(void, set_environment, bool (*)(unsigned, void *));
    CORE(void, set_video_refresh, void (*)(const void *, unsigned, unsigned, size_t));
    CORE(void, set_audio_sample, void (*)(int16_t, int16_t));
    CORE(void, set_audio_sample_batch, size_t (*)(const int16_t *, size_t));
    CORE(void, set_input_poll, void (*)(void));
    CORE(void, set_input_state, int16_t (*)(unsigned, unsigned, unsigned, unsigned));
    CORE(void, init, void);
    CORE(bool, load_game, const Game *);
    CORE(void, run, void);
    CORE(void *, get_memory_data, unsigned);
    CORE(size_t, get_memory_size, unsigned);
    CORE(void, unload_game, void);
    CORE(void, deinit, void);

    FILE *f = fopen(argv[1], "rb");
    if (!f) return fail("cannot read the ROM");
    fseek(f, 0, SEEK_END);
    size_t size = ftell(f);
    rewind(f);
    void *rom = malloc(size);
    if (!rom || fread(rom, 1, size, f) != size) return fail("cannot read the ROM");
    fclose(f);

    set_environment(on_environment);
    set_video_refresh(on_video);
    set_audio_sample(on_sample);
    set_audio_sample_batch(on_samples);
    set_input_poll(on_poll);
    set_input_state(on_input);
    init();
    Game game = {argv[1], rom, size, NULL};
    if (!load_game(&game)) return fail("the core refused the ROM (NDS_EMU_VERBOSE=1 says why)");
    EmuBox *box = find_box(get_memory_data(2), get_memory_size(2));
    if (!box) return fail("not a ROM made by `blood-nds emu` or `blood-nds test --rom`");
    if (testing) box->test = atoi(argv[4]);

    uint32_t shown = 0;
    int last = 0;
    for (; frame < limit && box->state == EMU_RUNNING; frame++) {
        if (step_count) play_script();
        run();
        answer(box);
        if (box->frames != shown) { shown = box->frames; last = frame; }
        for (int i = 0; i < step_count; i++)
            if (steps[i].shot && steps[i].from == frame) {
                char name[32];
                snprintf(name, sizeof name, "frame-%d", frame);
                save_screen(name);
            }
    }
    int state = box->state, code = box->code;
    if (state != EMU_RUNNING) for (int i = 0; i < 3; i++) run(); // let the last picture show
    save_screen("end");
    unload_game();
    deinit();
    fclose(log_file);
    fprintf(stderr, "%.1f s on the DS, %u frames shown in %d\n", frame / RATE, shown, frame);
    if (state == EMU_ENDED) return code ? 1 : 0;
    if (state == EMU_CRASHED) return 1;
    if (testing) { fprintf(stderr, "ran out of time\n"); return 3; }
    if (frame - last > HUNG) { fprintf(stderr, "hung: no frame since second %.1f\n", last / RATE); return 1; }
    return 0;
}