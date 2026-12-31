// `blood-nds lab play`: the program plays itself from a script on the card, takes pictures of both screens and goes
// back to the lab, without the network and without anyone at the console. No other build has any of this.
#include "runtime.h"
#ifdef NDS_PLAY
#include <fat.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "play.h"

// A tool that must not take such a ROM, as one that measures, looks for these bytes in it.
const char nds_play_mark[] = "blood-nds play build 1";
#define FOLDER "sd:/lab/play/"
#define SCRIPT FOLDER "play.txt"
#define STEPS 128
#define USUAL_LIMIT 300 // seconds

static PlayStep steps[STEPS];
static Play play = {.steps = steps, .room = STEPS, .limit = USUAL_LIMIT};
static bool playing, over, told;
static u32 began, still; // the frame it began in, and how many the pictures took, which the script does not count
static vu32 last_frame = ~0u; // past it, not even a program that hangs goes on

static void say(const char *text) { nds_log((const u8 *)text, strlen(text)); }
static void leave(const char *why) { over = true; say(why); play_leave(); }

void play_start(void) {
    char line[256];
    if (card_ready() && access(LAB_LOG, F_OK) == 0) play_leave(); // not of this program, so not even a word in it
    FILE *f = card_ready() ? fopen(SCRIPT, "r") : NULL;
    if (!f) leave("play: no script on the card");
    for (int n = 1; fgets(line, sizeof(line), f); n++) {
        const char *wrong = play_read(&play, line);
        for (int i = 0; !wrong && i < play.count; i++) if (steps[i].offline) wrong = "offline is only for the emulator";
        if (!wrong) continue;
        fclose(f);
        snprintf(line, sizeof(line), "play: line %d: %.90s", n, wrong);
        leave(line);
    }
    fclose(f);
    remove(SCRIPT);
    snprintf(line, sizeof(line), "play: %s, %d steps, %d waits, %d s", nds_play_mark, play.count, play.waits, play.limit);
    say(line);
    began = frame_count();
    last_frame = began + (play.limit + 10) * PLAY_RATE;
    playing = true;
}
bool play_too_long(void) { return frame_count() > last_frame; }
void play_heard(const char *line) {
    if (!playing || over) return;
    int old = enterCriticalSection(); // other threads write in the log too
    play_said(&play, line, frame_count() - began - still);
    leaveCriticalSection(old);
}
void play_end(void) {
    if (!playing || over || told) return;
    over = true;
    say(play_all_given(&play) ? "play: done" : "play: the program ended before the script");
}

// What the program gets: these keys and what the script holds. Whoever is at the console always wins.
u32 play_frame(u32 held, u32 *touch) {
    if (!playing || over) return held;
    static bool hands;
    if ((held || *touch) && !hands) { hands = true; say("play: someone is at the console too"); }
    PlayNow now;
    char line[120];
    // The limit counts all the time there is
    int at = frame_count() - began, what = at >= play.limit * PLAY_RATE ? PLAY_LIMIT : play_now(&play, at - still, &now);
    if (what == PLAY_LATE || what == PLAY_LIMIT) {
        nds_shot();
        if (what == PLAY_LIMIT) snprintf(line, sizeof(line), "play: over the limit of %d s", play.limit);
        else snprintf(line, sizeof(line), "play: %d s without \"%s\"", play.wait[play.part].seconds, play.wait[play.part].line);
        leave(line);
    }
    if (play.done && !told) {
        told = true;
        say("play: done");
        if (what == PLAY_RESET) leave("play: reset");
    }
    if (now.shot) {
        u32 start = frame_count();
        nds_shot();
        still += frame_count() - start;
        snprintf(line, sizeof(line), "play: the shot took %lu frames", frame_count() - start);
        u32 told_at = frame_count();
        say(line);
        still += frame_count() - told_at;
    }
    if (now.x >= 0 && !*touch) *touch = 0x10000 | now.x | now.y << 8;
    return held | now.keys;
}

// ---- pictures ----

// Only the main engine can capture what it shows. The other one's memory goes to the computer, and tools/lab/screens draws
// from it what the console did. What cannot be read back from its registers comes from video.c.
typedef struct {
    char magic[8];
    u32 main_mode, power;      // DISPCNT, and which engine is on the top screen
    u16 main_bright, sub_bright;
    u32 mode;                  // DISPCNT of the other one
    u16 control[4], window_in, window_out, blend, blend_alpha;
    SubPlace place;
    u16 palettes[512];
    u16 sprites[512];
} Picture;

vu32 play_pictures; // begun so far

static bool put(FILE *f, const void *from, u32 size) { return fwrite(from, 1, size, f) == size; }
static bool put_bank(FILE *f, u8 *room, const void *bank, u32 size) {
    DC_FlushRange(room, size);
    dmaCopyWords(3, bank, room, size);
    DC_InvalidateRange(room, size);
    return put(f, room, size);
}
void nds_shot(void) {
    static Picture p;
    static u32 shots;
    char name[64];
    u8 *room = memalign(32, 128 * 1024);
    if (!room || !card_ready()) { free(room); return say("no memory left for a shot"); }
    alive();
    canvas_frame();
    cothread_yield_irq(IRQ_VBLANK);
    play_pictures++;
    cothread_yield_irq(IRQ_VBLANK);
    memcpy(p.magic, "NDSSHOT1", 8);
    p.main_mode = REG_DISPCNT; p.power = REG_POWERCNT;
    p.main_bright = REG_MASTER_BRIGHT; p.sub_bright = REG_MASTER_BRIGHT_SUB;
    p.mode = REG_DISPCNT_SUB;
    for (int i = 0; i < 4; i++) p.control[i] = (&REG_BG0CNT_SUB)[i];
    p.window_in = SUB_WIN_IN; p.window_out = SUB_WIN_OUT;
    p.blend = REG_BLDCNT_SUB; p.blend_alpha = REG_BLDALPHA_SUB;
    video_place(&p.place);
    for (int i = 0; i < 512; i++) p.palettes[i] = BG_PALETTE_SUB[i];
    for (int i = 0; i < 512; i++) p.sprites[i] = OAM_SUB[i];
    snprintf(name, sizeof(name), FOLDER "shot-%lu.raw", ++shots);
    if (access(name, F_OK) == 0) { free(room); leave("play: the picture is already on the card"); }
    FILE *f = fopen(name, "wb");
    bool good = f && put(f, &p, sizeof(p)) && put_bank(f, room, (void *)0x06200000, 128 * 1024) && put_bank(f, room, (void *)0x06600000, 128 * 1024);
    if (good && (p.main_mode >> 16 & 3) == 2) // it shows a bank as it is
        good = put_bank(f, room, (u8 *)0x06800000 + (p.main_mode >> 18 & 3) * 0x20000, 256 * 192 * 2);
    else if (good) {
        // The top screen's sprites lend their bank, which room has a copy of
        vramSetBankD(VRAM_D_LCD);
        REG_DISPCAPCNT = DCAP_BANK(DCAP_BANK_VRAM_D) | DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_MODE(DCAP_MODE_A) |
                         DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) | DCAP_ENABLE;
        while (REG_DISPCAPCNT & DCAP_ENABLE) cothread_yield_irq(IRQ_VBLANK);
        DC_InvalidateRange(VRAM_D, 256 * 192 * 2);
        good = put(f, VRAM_D, 256 * 192 * 2);
        DC_FlushRange(room, 128 * 1024);
        dmaCopyWords(3, room, VRAM_D, 128 * 1024);
        vramSetBankD(VRAM_D_SUB_SPRITE);
    }
    if (f && fclose(f) != 0) good = false;
    free(room);
    alive();
    if (!good) return say("the card refused a shot");
    snprintf(name, sizeof(name), "shot %lu", shots);
    say(name);
}
#endif