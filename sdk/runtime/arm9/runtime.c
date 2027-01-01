// Boot, the frame, the controls, the log, saves and crashes.
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "runtime.h"
#include "functions.h" // generated: nds_functions[]
#ifdef NDS_LAB
#include "unlaunch.h"
#endif
#ifdef NDS_EMU
#include "emu.h"
#endif

#define TOUCHING 0x10000

extern int blood_main(int argc, char **argv, char **envp);

// Blood's allocator owns [__heap_base, nds_mem_pages() * 64 KiB). A stack made with NDS_STACK_KB comes right
// after it, so that going past its end and its marks reaches the last of the program's own heap, which is seldom
// in use, and not what the runtime needs to say so.
#define MARKED 512 // bytes below a stack that nothing may touch
#ifdef NDS_STACK_KB
#define STACK_BYTES (NDS_STACK_KB * 1024)
#define HEAP_AND_STACK (HEAP_BYTES + MARKED + STACK_BYTES)
#else
#define HEAP_AND_STACK HEAP_BYTES
#endif
#define HEAP_BYTES (NDS_HEAP_KB * 1024)
__attribute__((aligned(65536))) u8 __heap_base[HEAP_AND_STACK];
u32 nds_mem_pages(void) { return ((u32)__heap_base + HEAP_BYTES) >> 16; }

static u32 pressed, touch_word;
static vu32 quiet; // frames since the program last showed a sign of life
void (*space_frame)(void), (*tone_frame)(void), (*ui_frame)(void), (*net_frame)(void);
static void show_frame(void);

void alive(void) { quiet = 0; }

// ---- emulator ----

// In a build for the emulator, the program and sdk/nds/emulator.h talk through this box. It is read and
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
    for (char *c = marked; *c; c++) if (*c == '%') *c = 1; // which means something to the emulator
    nocashMessage(marked);
#else
    nocashWrite(line, len + 1);
#endif
#ifdef NDS_LAB
    // One thread at a time: while the card works, another one runs, and both would write at the same place of the file.
    static comutex_t busy;
    comutex_acquire(&busy);
    // Closed after every line, so a hang loses nothing.
    FILE *f = card_ready() ? fopen(LAB_LOG, "ab") : NULL;
    if (f) { fwrite(line, 1, len + 1, f); fclose(f); }
    comutex_release(&busy);
#endif
#ifdef NDS_PLAY
    line[len] = 0;
    play_heard(line);
#endif
}

#ifdef NDS_LAB
#define LAB_APP "sdmc:/lab/lab.nds"
static void lab_leave(void) {
    unlaunch_boot(LAB_APP);
    while (1) swiWaitForVBlank();
}

// The processor refused an instruction or an address. libnds would show its registers and wait with interrupts
// off, where lab_vblank cannot help. The program may have spoiled anything, and the card may be in the middle of
// something, so the request is ready from the start and nothing goes to the log.
static u8 lab_request[0x400] __attribute__((aligned(32)));
static void lab_exception(void) {
#ifdef NDS_EMU
    nocashMessage("nds> crash: processor exception\n");
    box->state = EMU_CRASHED;
#endif
    unlaunch_write_and_reset(lab_request);
}
static void lab_catch_exceptions(void) {
    if (!isDSiMode()) return; // keeps the screen of libnds
    unlaunch_request(lab_request, LAB_APP);
    setExceptionHandler(lab_exception);
}
#ifdef NDS_PLAY
_Noreturn void play_leave(void) { lab_leave(); __builtin_unreachable(); }
#endif
static void lab_vblank(void) {
    video_vblank();
#ifdef NDS_PLAY
    if (play_too_long()) lab_leave();
#endif
    if (++quiet > 60 * NDS_LAB_SECONDS) lab_leave();
}
#endif

// Keep a picture of the bottom screen, which only the main engine can capture, for the computer.
// Its bank is lent by the top screen's sprites for a frame. With lab play, play.c keeps both screens.
#ifndef NDS_PLAY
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
#endif

static void finish(const char *how, bool crashed, int code) {
    nds_log((const u8 *)how, strlen(how));
#ifdef NDS_PLAY
    play_end();
#endif
#ifdef NDS_EMU
    box->code = code;
    box->state = crashed ? EMU_CRASHED : EMU_ENDED;
#endif
#ifdef NDS_LAB
    lab_leave();
#endif
}

// ---- crash screen ----

#include "trap.h"

// Add the crash to the file crash_log of nds.toml, for whoever did not write down what the screen said. The file
// keeps the last ones, within a few KB. Nothing here asks for memory, which may be what ran out.
#ifdef NDS_CRASH_LOG
static void crash_keep(const char *what) {
    static char kept[4096];
    if (!card_ready()) return;
    int f = file_open(NDS_CRASH_LOG, strlen(NDS_CRASH_LOG), O_RDWR | O_CREAT);
    if (f < 0) return;
    char line[200];
    time_t now = time(NULL);
    struct tm *t = gmtime(&now);
    int n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d  %s  (%s %s)\n", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday,
                     t->tm_hour, t->tm_min, t->tm_sec, what, NDS_SAVE_NAME, NDS_BUILD);
    if (n >= (int)sizeof(line)) { n = sizeof(line) - 1; line[n - 1] = '\n'; }
    s32 size = lseek(f, 0, SEEK_END), from = size + n > (s32)sizeof(kept) ? size - (s32)sizeof(kept) / 2 : size;
    s32 left = size - from;
    // Too long: only its last half stays, from the start of a line.
    if (left && lseek(f, from, SEEK_SET) == from && read(f, kept, left) == left) {
        char *start = memchr(kept, '\n', left);
        left = start ? left - (++start - kept) : 0;
        lseek(f, 0, SEEK_SET);
        if (left && write(f, start, left) != left) left = 0;
        ftruncate(f, left);
        lseek(f, left, SEEK_SET);
    }
    write(f, line, n);
#ifdef NDS_EMU
    // The card goes away with the emulator, so tests/run reads here what stayed.
    s32 all = lseek(f, 0, SEEK_END);
    lseek(f, 0, SEEK_SET);
    left = read(f, kept, sizeof(kept));
    s32 first = 0, last = left - 1;
    while (first < left && kept[first] != '\n') first++;
    while (last > 0 && kept[last - 1] != '\n') last--;
    snprintf(line, sizeof(line), "crash log: %ld bytes, from %.*s to", (long)all, (int)first, kept);
    nds_log((const u8 *)line, strlen(line));
    if (last >= 0 && left > last) nds_log((const u8 *)kept + last, left - last - 1);
#endif
    close(f);
}
#endif

_Noreturn void stop(const char *why, const char *where) {
#ifdef NDS_ARM7
    nds_ipc_stop();
#endif
    crash_screen();
    printf("\n BLOOD STOPPED\n\n %s\n\n %s", why, where);
    fflush(stdout);
#ifdef NDS_ARM7
    if (nds7_has(NDS7_SOUND))
#endif
        for (int i = 0; i < 16; i++) soundKill(i);
    char line[256];
    snprintf(line, sizeof(line), "crash: %s %s", why, where);
    for (char *c = line, *to = line; ; c++) {
        if (*c == '\n') *c = ' ';
        if (*c != ' ' || c[1] != ' ') *to++ = *c;
        if (!*c) break;
    }
#ifdef NDS_CRASH_LOG
    crash_keep(line);
#endif
    finish(line, true, 1);
    while (1) swiWaitForVBlank();
}

_Noreturn void nds_trap(const Trap *t) {
    u32 kind = t && t->kind < sizeof(trap_names) / sizeof(trap_names[0]) ? t->kind : 0;
    char where[224] = "";
    int n = 0;
    // len is 0 when fn holds a function id instead of its name.
    if (t && t->kind)
        n = snprintf(where, 96, "in %s\n (expr %ld)", t->len ? t->fn : function_name((u32)t->fn), (long)(s32)t->expr);
    if (kind == 7) // out of memory
        snprintf(where + (n < 95 ? n : 95), sizeof(where) - 95,
                 "\n\n heap_kb is %d: raise it, or lower\n room in nds_ui.Look", NDS_HEAP_KB);
    stop(trap_names[kind], where);
}

// ---- the stacks ----

// Going past the end of a stack writes over other data without a word, so what is free is marked. The marks
// tell how deep it has been, and the last ones are looked at to stop the program when it went too far.
static bool overflowed(const vu32 *end) {
    for (int i = 0; i < 8; i++) if (end[i] != UNTOUCHED) return true;
    return false;
}

// The program's stack is what is left of the 16 KB of fast memory, 11.4 KB, and goes on below it in SPILL
// bytes of main memory. Those are the last ones malloc would give out, on a DS and on a DSi, so main takes
// them from it first. They are slower, and on a DS they have no cache. With NDS_STACK_KB the program has a
// stack of its own instead, all in main memory.
//
// Two things look after it. A function of the program with 256 bytes of locals or more asks as it begins
// whether they fit, and stops the program before it writes anything (tools/llvm/stack.blood puts that in). Smaller ones,
// and C, whose locals are under 200 bytes, cannot pass over the MARKED bytes without writing there.
extern u32 __sp_usr[], nds_stack_end[];
#define STACK_END nds_stack_end
#define TEXT(x) #x
#define SET_END(x) __asm__(".global nds_stack_end\n.set nds_stack_end, " TEXT(x))
#ifdef NDS_STACK_KB
SET_END(__heap_base + HEAP_BYTES + MARKED);
#define STACK_TOP (STACK_END + STACK_BYTES / 4)
#ifdef NDS_DTCM_DATA
// main still runs in fast memory. Keep malloc away from as much as it has with 8 KB of data.
static bool take_stack(void) { return reduceHeapSize(NDS_DTCM_DATA - 8192) == 0; }
#else
static bool take_stack(void) { return true; }
#endif
#else
// tools/build/link.blood gives NDS_DTCM_DATA when the program has more than 8 KB of data in fast memory. The
// stack keeps its 27 KB: what the data takes above the usual 2 KB comes from main memory.
#ifdef NDS_DTCM_DATA
#define SPILL (16384 + NDS_DTCM_DATA - 2048)
#else
#define SPILL 16384
#endif
#define DTCM 0x02FF4000 // __dtcm_start
SET_END(DTCM - SPILL);
#define STACK_TOP __sp_usr
static bool take_stack(void) { return reduceHeapSize(SPILL + MARKED) == 0; } // fails when malloc already gave some of it out
#endif
__attribute__((noinline)) static void mark_stack(void) {
    vu32 *end = STACK_TOP;
#ifndef NDS_STACK_KB
    end = (vu32 *)__builtin_frame_address(0) - 64; // this one is in use
#endif
    for (vu32 *at = STACK_END - MARKED / 4; at < end; at++) *at = UNTOUCHED;
}
u32 nds_stack_used(void) {
    vu32 *at = STACK_END;
    while (at < (vu32 *)STACK_TOP && *at == UNTOUCHED) at++;
    return (u32)STACK_TOP - (u32)at;
}
__attribute__((used)) _Noreturn static void stack_overflow(void) {
    stop("stack overflow", "in this frame or before:\n keep less in locals, mark big\n parts @inline(never), or set a\n larger stack_kb in nds.toml");
}
// Where a function goes that has no room. What is in the stack is of no use any more, so this begins it again.
__attribute__((naked, noreturn, used)) void nds_too_deep(void) {
    __asm__("ldr sp, =%c0\n b stack_overflow" :: "i"(STACK_TOP));
}
// Marks stay changed, so an eighth of them in each frame finds what wrote there.
static void check_marks(void) {
    static u32 at;
    if (overflowed(STACK_END - MARKED / 4 + at) || overflowed(STACK_END - MARKED / 4 + at + 8)) stack_overflow();
    at = (at + 16) % (MARKED / 4);
}
static void check_stack(void) { for (int i = 0; i < 8; i++) check_marks(); }
// For a thread of `size` bytes, the first thing it does. The bytes above it are taken for used.
u32 *thread_paint(u32 size) {
    u32 here = (u32)__builtin_frame_address(0);
    u32 *low = (u32 *)((here - size + 512) & ~3);
    for (vu32 *p = low; p < (vu32 *)(here - 256); p++) *p = UNTOUCHED;
    return low;
}
// The last thing it does. `most` is the most any of its kind has used.
void thread_check(const char *name, const u32 *low, u32 size, u32 *most) {
    if (overflowed(low)) stop("stack overflow, in the runtime", name);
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
#ifdef NDS_ARM7
    (void)nds_ipc_result(); // Show a fault even if the game never reads its queues.
#endif
    if (ui_frame) ui_frame();
    video_frame();
}
u32 nds_frame(void) {
    check_marks();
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
#ifdef NDS_PLAY
    static u32 before;
    held = play_frame(held & 0xFFF, &touch_word);
    pressed = held & ~before;
    before = held;
#endif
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
__attribute__((naked, noipa)) static int run_on(void *top, int argc, char **argv) {
    __asm__("push {r4, lr}\n mov r4, sp\n mov sp, r0\n mov r0, r1\n mov r1, r2\n mov r2, #0\n"
            "bl blood_main\n mov sp, r4\n pop {r4, pc}\n");
}
static int run_program(int argc, char **argv) {
    int code = run_on(STACK_TOP, argc, argv);
    char how[48];
    snprintf(how, sizeof(how), "stack used %lu of %lu", nds_stack_used(), (u32)STACK_BYTES);
    nds_log((const u8 *)how, strlen(how));
    return code;
}
#else
static int run_program(int argc, char **argv) { return blood_main(argc, argv, NULL); }
#endif
int main(int argc, char **argv) {
    bool stack_ours = take_stack(); // before anything uses malloc
    defaultExceptionHandler();
#ifdef NDS_LAB
    lab_catch_exceptions();
#endif
    if (isDSiMode()) setCpuClock(NDS_DSI); // loaders leave it either way
    video_init();
#ifdef NDS_ARM7
    if (!nds_ipc_attach()) stop("ARM7 startup failed", "custom entry must call System.ready()");
    // The ARM7 bootstrap has already enabled sound. A second enable
    // would clear channels that its application may already be using.
#else
    soundEnable();
#endif
#ifdef NDS_LAB
    irqSet(IRQ_VBLANK, lab_vblank);
#else
    irqSet(IRQ_VBLANK, video_vblank);
#endif
    if (!stack_ours) stop("out of memory", "no room for the stack: use less\n before the program starts");
    mark_stack();
#ifdef NDS_PLAY
    play_start();
#endif
    int code = run_program(argc, argv);
#ifdef NDS_ARM7
    nds_ipc_stop();
    u32 start = systemCounterGetTicks();
    while (!nds_ipc_result() && (u32)systemCounterGetTicks() - start < BUS_CLOCK / 64 / 4)
        nds_ipc_wait();
#endif
    check_stack();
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
