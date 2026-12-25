// Boot, the frame, the controls, the log, saves and crashes.
#include <errno.h>
#include <fat.h>
#include <stdlib.h>
#include <string.h>

#include "functions.h" // generated: nds_functions[]
#include "runtime.h"
#ifdef NDS_LAB
#include "unlaunch.h"
#endif
#ifdef NDS_EMU
#include "emu.h"
#endif

#define TOUCHING 0x10000

extern int blood_main(int argc, char **argv, char **envp);

// Blood's allocator owns [__heap_base, nds_mem_pages() * 64 KiB).
__attribute__((aligned(65536))) u8 __heap_base[NDS_HEAP_KB * 1024];
u32 nds_mem_pages(void) { return ((u32)__heap_base + sizeof(__heap_base)) >> 16; }

static u32 pressed, touch_word;
static vu32 quiet; // frames since the program last showed a sign of life
void (*space_frame)(void), (*tone_frame)(void), (*ui_frame)(void), (*net_frame)(void);
static void show_frame(void);

void alive(void) { quiet = 0; }

bool card_ready(void) {
    static int state; // 0 unknown, 1 ready, 2 missing
    if (!state) state = fatInitDefault() ? 1 : 2;
    return state == 1;
}

// ---- emulator ----

// In a build for the emulator, the program and nds/emulator.h talk through this box. It is read and
// written past the cache, because the emulator writes to memory directly.
#ifdef NDS_EMU
static EmuBox emu_box __attribute__((aligned(32), used)) = {.magic = EMU_MAGIC};
#define box ((volatile EmuBox *)memUncached(&emu_box))
static u32 emu_ask(u32 what, u32 a, u32 b, u32 c) {
    box->a = a; box->b = b; box->c = c;
    box->ask = what;
    while (box->ask) cothread_yield_irq(IRQ_VBLANK);
    return box->answer;
}
u32 nds_emu_test(void) { return box->test; }
void nds_emu_hold(u32 keys, u32 touch) { emu_ask(EMU_HOLD, keys, touch, 0); }
u32 nds_emu_pixel(u32 screen, u32 x, u32 y) {
    show_frame();
    return emu_ask(EMU_PIXEL, screen, x, y);
}
void emu_calls_at(void *where) { box->calls = (u32)where; }
#endif

// ---- log and lab ----

// A lab build (blood-nds lab run) keeps its log and screens in /lab on the SD card and restarts
// into the lab app when it ends, so a computer can run it without anyone at the console.
void nds_log(const u8 *text, u32 len) {
    char line[121];
    if (len > 119) len = 119;
    memcpy(line, text, len);
    line[len] = '\n';
    line[len + 1] = 0;
#ifdef NDS_EMU
    static char marked[128]; // emulator.h tells the game's lines from the emulator's by the mark
    snprintf(marked, sizeof(marked), "nds> %s", line);
    nocashMessage(marked);
#else
    nocashWrite(line, len + 1);
#endif
#ifdef NDS_LAB
    if (!card_ready()) return;
    // Closed after every line, so a hang loses nothing.
    FILE *f = fopen("sd:/lab/out.log", "ab");
    if (f) { fwrite(line, 1, len + 1, f); fclose(f); }
#endif
}

#ifdef NDS_LAB
static void lab_leave(void) {
    unlaunch_boot("sdmc:/lab/lab.nds");
    while (1) swiWaitForVBlank();
}
static void lab_vblank(void) {
    video_vblank();
    if (++quiet > 60 * NDS_LAB_SECONDS) lab_leave();
}
#endif

// Keep a picture of the bottom screen, which only the main engine can capture, for the computer.
// Its bank is lent by the top screen's sprites for a frame.
void nds_shot(void) {
#ifdef NDS_EMU
    char said[24];
    canvas_frame();
    snprintf(said, sizeof(said), "shot %lu", emu_ask(EMU_SHOT, 0, 0, 0));
    nds_log((const u8 *)said, strlen(said));
#endif
#ifdef NDS_LAB
    static u32 shots;
    char name[40];
    u8 *lent = malloc(128 * 1024);
    if (!lent || !card_ready()) {
        free(lent);
        return nds_log((const u8 *)"no memory left for a shot", 25);
    }
    canvas_frame();
    vramSetBankD(VRAM_D_LCD);
    dmaCopy(VRAM_D, lent, 128 * 1024);
    REG_DISPCAPCNT = DCAP_BANK(DCAP_BANK_VRAM_D) | DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_MODE(DCAP_MODE_A) |
                     DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) | DCAP_ENABLE;
    while (REG_DISPCAPCNT & DCAP_ENABLE) cothread_yield_irq(IRQ_VBLANK);
    snprintf(name, sizeof(name), "sd:/lab/shot-%lu.raw", ++shots);
    FILE *f = fopen(name, "wb");
    DC_InvalidateRange(VRAM_D, 256 * 192 * 2);
    if (f) { fwrite(VRAM_D, 1, 256 * 192 * 2, f); fclose(f); }
    dmaCopy(lent, VRAM_D, 128 * 1024);
    vramSetBankD(VRAM_D_SUB_SPRITE);
    free(lent);
    snprintf(name, sizeof(name), "shot %lu", shots);
    nds_log((const u8 *)name, strlen(name));
#endif
}

static void finish(const char *how, bool crashed, int code) {
    nds_log((const u8 *)how, strlen(how));
#ifdef NDS_EMU
    box->code = code;
    box->state = crashed ? EMU_CRASHED : EMU_ENDED;
#endif
#ifdef NDS_LAB
    lab_leave();
#endif
}

// ---- crash screen ----

// What Blood records before it stops (@__blood_last_trap in its runtime).
typedef struct { u32 kind, expr; const char *fn; u32 len; } Trap;

static const char *const trap_names[] = {
    "stopped", "integer overflow", "division by zero", "shift too large", "index out of bounds",
    "requires not met", "ensures not met", "out of memory", "step budget spent", "assertion failed",
    "arena out of memory", "heap budget spent", "callback off thread", "host memory limit",
    "call depth limit", "copy budget spent", "host step limit", "empty read", "use after free",
    "double free", "changed under a view", "deadlock",
};

static const char *function_name(u32 id) {
    for (u32 i = 0; nds_functions[i].id; i++)
        if (nds_functions[i].id == id) return nds_functions[i].name;
    return "?";
}

_Noreturn void stop(const char *why, const char *where) {
    crash_screen();
    printf("\n BLOOD STOPPED\n\n %s\n\n %s", why, where);
    fflush(stdout);
    for (int i = 0; i < 16; i++) soundKill(i);
    char line[120];
    snprintf(line, sizeof(line), "crash: %s %s", why, where);
    for (char *c = line; *c; c++) if (*c == '\n') *c = ' ';
    finish(line, true, 1);
    while (1) swiWaitForVBlank();
}

_Noreturn void nds_trap(const Trap *t) {
    u32 kind = t && t->kind < sizeof(trap_names) / sizeof(trap_names[0]) ? t->kind : 0;
    char where[96] = "";
    // len is 0 when fn holds a function id instead of its name.
    if (t && t->kind)
        snprintf(where, sizeof(where), "in %s\n (expr %ld)", t->len ? t->fn : function_name((u32)t->fn), (long)(s32)t->expr);
    stop(trap_names[kind], where);
}

// ---- the stacks ----

// Running past the end of a stack writes over other memory without a word. So the last words of each
// hold a pattern, and what finds it changed stops the program and says so.
#define UNTOUCHED 0xB100D5AF
#define GUARD 8 // words
static bool guard_broken(const u32 *low) {
    for (u32 i = 0; i < GUARD; i++) if (low[i] != UNTOUCHED) return true;
    return false;
}
#ifdef NDS_STACK_KB
static u32 stack[NDS_STACK_KB * 256] __attribute__((aligned(32)));
#else
#define stack ((u32 *)__dtcm_start)
#endif
static void check_stack(void) {
    if (guard_broken(stack)) stop("the stack is full", "set a larger stack_kb\n in nds.toml");
}
// For a thread of `size` bytes, the first thing it does. The bytes above it are taken for used.
u32 *thread_paint(u32 size) {
    u32 here = (u32)__builtin_frame_address(0);
    u32 *low = (u32 *)((here - size + 512) & ~3);
    for (u32 *p = low; p < (u32 *)(here - 256); p++) *p = UNTOUCHED;
    return low;
}
// The last thing it does. `most` is the most any of its kind has used.
void thread_check(const char *name, const u32 *low, u32 size, u32 *most) {
    if (guard_broken(low)) stop("a thread's stack is full", name);
    u32 spare = 0;
    while (spare < size / 4 && low[spare] == UNTOUCHED) spare++;
    u32 used = size - spare * 4;
    if (used <= *most) return;
    *most = used;
#if defined(NDS_EMU) || defined(NDS_LAB)
    char how[64];
    snprintf(how, sizeof(how), "stack of %s: used %lu of %lu", name, used, size);
    nds_log((const u8 *)how, strlen(how));
#endif
}

// ---- frame and controls ----

// Put what the game drew on the screens.
static void show_frame(void) {
    alive();
    if (space_frame) space_frame();
    cothread_yield_irq(IRQ_VBLANK); // other threads, such as the network's, run meanwhile
    if (ui_frame) ui_frame();
    video_frame();
}
u32 nds_frame(void) {
    check_stack();
    show_frame();
#ifdef NDS_EMU
    box->frames++;
#endif
    if (tone_frame) tone_frame();
    if (net_frame) net_frame();
    scanKeys();
    u32 held = keysHeld();
    pressed = keysDown() & 0xFFF;
    touch_word = 0;
    if (held & KEY_TOUCH) {
        touchPosition t;
        touchRead(&t);
        touch_word = TOUCHING | (t.px & 0xFF) | (t.py & 0xFF) << 8;
    }
    return held & 0xFFF;
}
u32 nds_pressed(void) { return pressed; }
u32 nds_touch(void) { return touch_word; }

// ---- save file ----

u32 nds_save_read(u8 *out, u32 room) {
    if (!card_ready()) return 0;
    FILE *f = fopen(NDS_SAVE_NAME ".sav", "rb");
    // A write that lost power after removing the old save left the new one here.
    if (!f) f = fopen(NDS_SAVE_NAME ".tmp", "rb");
    if (!f) return 0;
    u32 n = fread(out, 1, room, f);
    fclose(f);
    return n;
}

u32 nds_save_write(const u8 *data, u32 len) {
    if (!card_ready()) return 0;
    // Write beside the old save first, so losing power never costs both.
    FILE *f = fopen(NDS_SAVE_NAME ".tmp", "wb");
    if (!f) return 0;
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok) return 0;
    remove(NDS_SAVE_NAME ".sav");
    return rename(NDS_SAVE_NAME ".tmp", NDS_SAVE_NAME ".sav") == 0;
}

#ifdef NDS_STACK_KB
// The DS's own stack is what is left of 16 KB of fast memory. A program that needs more, or a deep
// library such as `ui`, gets one in main memory.
__attribute__((naked, noinline)) static int run_on(void *top, int argc, char **argv) {
    __asm__("push {r4, lr}\n mov r4, sp\n mov sp, r0\n mov r0, r1\n mov r1, r2\n mov r2, #0\n"
            "bl blood_main\n mov sp, r4\n pop {r4, pc}\n");
}
static int run_program(int argc, char **argv) {
    for (u32 i = 0; i < NDS_STACK_KB * 256; i++) stack[i] = UNTOUCHED;
    int code = run_on(stack + NDS_STACK_KB * 256, argc, argv);
    check_stack();
    u32 spare = 0;
    while (spare < NDS_STACK_KB * 256 && stack[spare] == UNTOUCHED) spare++;
    char how[48];
    snprintf(how, sizeof(how), "stack used %lu of %lu", (u32)sizeof(stack) - spare * 4, (u32)sizeof(stack));
    nds_log((const u8 *)how, strlen(how));
    return code;
}
#else
static int run_program(int argc, char **argv) {
    for (u32 i = 0; i < GUARD; i++) stack[i] = UNTOUCHED;
    int code = blood_main(argc, argv, NULL);
    check_stack();
    return code;
}
#endif
int main(int argc, char **argv) {
    defaultExceptionHandler();
    if (isDSiMode()) setCpuClock(NDS_DSI); // loaders leave it either way
    video_init();
    soundEnable();
#ifdef NDS_LAB
    irqSet(IRQ_VBLANK, lab_vblank);
#else
    irqSet(IRQ_VBLANK, video_vblank);
#endif
    int code = run_program(argc, argv);
    char how[32];
    snprintf(how, sizeof(how), "end: %d", code);
    finish(how, false, code);
#ifndef NDS_EMU
    // Back to the loader that opened this, or to the console's menu.
    if (code == 0) exit(0);
#endif
    snprintf(how, sizeof(how), "program ended (%d)", code);
    if (!ui_frame) text_put(TOP, 22, 1, how, strlen(how));
    else if (code != 0) { // a screen of points has no letters of the console
        crash_screen();
        printf("\n %s", how);
        fflush(stdout);
        while (1) swiWaitForVBlank();
    }
    while (1) nds_frame();
}

// Half floats: LLVM calls these, and this libgcc has no copy for ARMv5TE.
float __aeabi_h2f(u16 h) {
    union { u32 u; float f; } v;
    u32 sign = (u32)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023;
    if (e == 31) v.u = sign | 0x7F800000 | m << 13;
    else if (e) v.u = sign | (e + 112) << 23 | m << 13;
    else { v.f = (float)m * 0x1p-24f; v.u |= sign; }
    return v.f;
}
u16 __aeabi_f2h(float f) {
    union { float f; u32 u; } v = {f};
    u32 sign = v.u >> 16 & 0x8000, a = v.u & 0x7FFFFFFF;
    if (a > 0x7F800000) return sign | 0x7E00;
    if (a >= 0x47800000) return sign | 0x7C00;
    u32 shift = 13, m = a;
    if (a < 0x38800000) { // too small for a normal half
        u32 e = a >> 23;
        if (e < 102) return sign;
        shift = 126 - e;
        m = (a & 0x7FFFFF) | 0x800000;
    } else m = a - (112u << 23);
    u32 r = m >> shift, rest = m & ((1u << shift) - 1), half = 1u << (shift - 1);
    if (rest > half || (rest == half && (r & 1))) r++;
    return sign | r;
}
