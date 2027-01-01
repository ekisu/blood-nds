// An emulated DS without a window: melonDS DS, a libretro core, which is a library that runs one
// frame per call. tools/emulator/emu.c runs a whole game on it and emulated.c the tests of this computer.
// Whoever includes this writes game_said() and keep_shot().
#include <dlfcn.h>
#include <ftw.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emu.h"

static void game_said(const char *line); // a line of the game's log
static void keep_shot(int number);       // nds.Log.shot, and the frame is on the screen

static const char *folder; // where the core keeps its files, such as the SD card
static bool verbose;       // say what the core says
static int frame;          // frames the console has run
static bool cut, news;     // whether the internet is cut off, and the core has yet to hear of it
static bool dsi;           // the ROM has dsi = true
static bool live;          // today's date and a real server
static bool replay;        // a controller decides when to run the next frame
static bool replay_network; // only when there is nothing but the controller's local network
static bool (*provide_vfs)(void *); // the replay card, if any

// ---- the core's settings ----

// The same console every time, with a fixed clock. It is a DSi for ROMs with dsi = true, and a DS for others.
static const char *const options[][2] = {
    {"melonds_console_mode", "auto"}, {"melonds_sysfile_mode", "builtin"}, {"melonds_boot_mode", "direct"},
    {"melonds_jit_enable", "enabled"}, {"melonds_render_mode", "software"}, {"melonds_threaded_renderer", "disabled"},
    {"melonds_show_cursor", "disabled"}, {"melonds_touch_mode", "touch"}, {"melonds_screen_layout1", "top-bottom"},
    {"melonds_number_of_screen_layouts", "1"}, {"melonds_screen_gap", "0"},
    {"melonds_dsi_sdcard", "enabled"}, {"melonds_dsi_sdcard_sync_sdcard_to_host", "disabled"},
    {"melonds_homebrew_sdcard", "enabled"}, {"melonds_homebrew_sync_sdcard_to_host", "disabled"},
    {"melonds_start_time_mode", "absolute"}, {"melonds_start_time_absolute_year", "2026"},
    {"melonds_start_time_absolute_month", "1"}, {"melonds_start_time_absolute_day", "1"},
    {"melonds_start_time_absolute_hour", "12"}, {"melonds_start_time_absolute_minute", "0"},
    {"melonds_start_time_absolute_second", "0"},
    // Its Wi-Fi is an open network, already in the console's settings, and goes through this computer.
    {"melonds_network_mode", "indirect"}, {"melonds_firmware_wfc_dns", "10.64.64.2"},
};

// Read a copy of the controller's card. Only live games take their date from the host.
static const char *const card_options[][2] = {
    {"melonds_homebrew_sync_sdcard_to_host", "enabled"}, {"melonds_dsi_sdcard_sync_sdcard_to_host", "enabled"}, // or it does not read the folder of the card
    {"melonds_mic_input", "noise"}, {"melonds_mic_input_active", "always"}, // HTTPS makes its keys from it
};

// ---- controls ----

static uint32_t held; // the DS's key bits
static bool touching;
static int touch_x, touch_y;
// libretro's joypad button for each DS key: A B Select Start Right Left Up Down R L X Y
static const int pad[12] = {8, 0, 2, 3, 7, 6, 4, 5, 11, 10, 9, 1};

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
    for (char *c = line; *c; c++) if (*c == 1) *c = '%';
    game_said(line);
}

typedef struct { const char *key, *value; } Variable;
static bool on_environment(unsigned what, void *data) {
    switch (what & 0xFFFF) {
    case 3: *(bool *)data = true; return true; // may repeat a frame
    case 9: case 31: *(const char **)data = folder; return true; // its folders
    case 10: return *(int *)data == 1; // XRGB8888
    case 15: {
        Variable *v = data;
        v->value = NULL;
        for (size_t i = 0; i < sizeof options / sizeof *options; i++)
            if (!strcmp(options[i][0], v->key)) v->value = options[i][1];
        for (size_t i = 0; (live || replay) && i < sizeof card_options / sizeof *card_options; i++)
            if (!strcmp(card_options[i][0], v->key)) v->value = card_options[i][1];
        if (live && !strcmp(v->key, "melonds_start_time_mode")) v->value = "real";
        // With this card in, the core says it opened the ROM from there, and a DSi's games would use it, not their own
        if (dsi && !strcmp(v->key, "melonds_homebrew_sdcard")) v->value = "disabled";
        // Only the slower interpreter checks the protection of the memory: see tests/faults
        const char *jit = getenv("NDS_EMU_JIT");
        if (jit && !strcmp(jit, "0") && !strcmp(v->key, "melonds_jit_enable")) v->value = "disabled";
        if ((cut || (replay && !replay_network)) && !strcmp(v->key, "melonds_network_mode")) v->value = "disabled";
        return v->value != NULL;
    }
    case 17: *(bool *)data = news; news = false; return true;
    case 27: *(void **)data = (void *)on_log; return true;
    case 45: return provide_vfs && provide_vfs(data);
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

static uint32_t png_sum(uint32_t sum, const uint8_t *p, size_t n) {
    while (n--) {
        sum ^= *p++;
        for (int i = 0; i < 8; i++) sum = sum >> 1 ^ (sum & 1 ? 0xEDB88320u : 0);
    }
    return sum;
}
static void big(uint8_t *to, uint32_t v) { to[0] = v >> 24; to[1] = v >> 16; to[2] = v >> 8; to[3] = v; }
static void png_part(FILE *f, const char *kind, const uint8_t *data, uint32_t n) {
    uint8_t word[4];
    big(word, n);
    fwrite(word, 1, 4, f);
    fwrite(kind, 1, 4, f);
    fwrite(data, 1, n, f);
    big(word, ~png_sum(png_sum(~0u, (const uint8_t *)kind, 4), data, n));
    fwrite(word, 1, 4, f);
}
// Both screens, the top one first, as a PNG that is not compressed.
static bool save_screen(const char *path) {
    FILE *f = pixels ? fopen(path, "wb") : NULL;
    if (!f) return false;
    uint32_t row = 1 + width * 3, a = 1, b = 0;
    uint8_t *data = malloc(2 + height * (5 + row) + 4), *to = data;
    if (!data) { fclose(f); return false; }
    *to++ = 0x78; *to++ = 0x01;
    for (unsigned y = 0; y < height; y++) {
        *to++ = y + 1 == height; // one stored block for each row
        *to++ = row; *to++ = row >> 8; *to++ = ~row; *to++ = ~row >> 8;
        uint8_t *start = to;
        *to++ = 0;
        for (unsigned x = 0; x < width; x++) {
            const uint8_t *p = pixels + y * pitch + x * 4;
            *to++ = p[2]; *to++ = p[1]; *to++ = p[0];
        }
        for (; start < to; start++) { a = (a + *start) % 65521; b = (b + a) % 65521; }
    }
    big(to, b << 16 | a);
    to += 4;
    uint8_t head[13] = {0};
    big(head, width);
    big(head + 4, height);
    head[8] = 8; head[9] = 2; // 8 bits of red, green and blue
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    png_part(f, "IHDR", head, sizeof head);
    png_part(f, "IDAT", data, to - data);
    png_part(f, "IEND", NULL, 0);
    free(data);
    return fclose(f) == 0;
}
static uint32_t color_at(uint32_t screen, uint32_t x, uint32_t y) {
    if (!screen) y += 192; // the top screen comes first
    if (!pixels || x >= width || y >= height) return 0;
    const uint8_t *p = pixels + y * pitch + x * 4;
    return p[2] >> 3 | (p[1] >> 3) << 5 | (p[0] >> 3) << 10;
}

// ---- the game's requests ----

static int shots;
static EmuBox *box;
static void answer(void) {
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
        box->answer = ++shots;
        keep_shot(shots);
    }
    box->ask = 0;
}

static const uint32_t box_magic[4] = EMU_MAGIC;
// A program that ran far past its stack or a list in C may have written over the box. Then nothing in it holds.
static bool box_lost(void) { return box->state > EMU_CRASHED || memcmp(box->magic, box_magic, sizeof box_magic) != 0; }
static EmuBox *find_box(uint8_t *memory, size_t size) {
    for (size_t at = 0; memory && at + sizeof(EmuBox) <= size; at += 4)
        if (!memcmp(memory + at, box_magic, sizeof box_magic)) return (EmuBox *)(memory + at);
    return NULL;
}

// ---- on and off ----

static void *core, *rom;
static uint8_t *memory; // the DS's main memory
static void (*run_frame)(void);
#define CORE(type, name) ((type)dlsym(core, "retro_" name))

// Turn on a DS with this ROM in it. Returns what went wrong, or NULL.
static const char *console_on(const char *core_path, const char *rom_path) {
    typedef struct { const char *path; const void *data; size_t size; const char *meta; } Game;
    if (!core && !(core = dlopen(core_path, RTLD_NOW))) return dlerror();
    FILE *f = fopen(rom_path, "rb");
    if (!f) return "cannot read the ROM";
    fseek(f, 0, SEEK_END);
    size_t size = ftell(f);
    rewind(f);
    rom = malloc(size);
    bool good = rom && fread(rom, 1, size, f) == size;
    fclose(f);
    if (!good) return "cannot read the ROM";
    dsi = size > 0x12 && ((unsigned char *)rom)[0x12] == 3; // 2, for both consoles, runs on a DS
    frame = shots = 0;
    held = 0;
    touching = cut = news = false;
    pixels = NULL;
    CORE(void (*)(void *), "set_environment")(on_environment);
    CORE(void (*)(void *), "set_video_refresh")(on_video);
    CORE(void (*)(void *), "set_audio_sample")(on_sample);
    CORE(void (*)(void *), "set_audio_sample_batch")(on_samples);
    CORE(void (*)(void *), "set_input_poll")(on_poll);
    CORE(void (*)(void *), "set_input_state")(on_input);
    CORE(void (*)(void), "init")();
    Game game = {rom_path, rom, size, NULL};
    if (!CORE(bool (*)(const Game *), "load_game")(&game)) return "the core refused the ROM (NDS_EMU_VERBOSE=1 says why)";
    run_frame = CORE(void (*)(void), "run");
    memory = CORE(void *(*)(unsigned), "get_memory_data")(2);
    box = find_box(memory, CORE(size_t (*)(unsigned), "get_memory_size")(2));
    return box ? NULL : "this ROM was not built for the emulator";
}
static int remove_one(const char *path, const struct stat *s, int kind, struct FTW *at) { (void)s; (void)kind; (void)at; return remove(path); }
static bool remove_folder(const char *path) { return nftw(path, remove_one, 8, FTW_DEPTH | FTW_PHYS) == 0; }
static void console_off(void) {
    CORE(void (*)(void), "unload_game")();
    CORE(void (*)(void), "deinit")();
    free(rom);
    rom = NULL;
    box = NULL;
}
