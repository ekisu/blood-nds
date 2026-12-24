// C side of nds.Shim (nds/hardware.blood) plus boot, allocator arena and crash screen.
// Keep the nds_* functions in step with that file.
#include <fat.h>
#include <nds.h>
#include <stdio.h>
#include <string.h>

#include "assets.h" // generated: nds_assets[], nds_asset_count
#include "config.h" // generated: NDS_HEAP_KB, NDS_SAVE_NAME
#include "functions.h" // generated: nds_functions[]

#define SPRITES 128
#define MAX_ASSETS 256
#define TOUCHING 0x10000

extern int blood_main(int argc, char **argv, char **envp);

// Blood's allocator owns [__heap_base, nds_mem_pages() * 64 KiB).
__attribute__((aligned(65536))) u8 __heap_base[NDS_HEAP_KB * 1024];
u32 nds_mem_pages(void) { return ((u32)__heap_base + sizeof(__heap_base)) >> 16; }

static PrintConsole *top;
static u16 *gfx[MAX_ASSETS];
static u32 pressed, touch_word;
static int tone_id = -1;
static u32 tone_frames;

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

static _Noreturn void stop(const char *why, const char *where) {
    consoleSelect(top);
    consoleClear();
    BG_PALETTE_SUB[0] = RGB15(12, 0, 0);
    printf("\n BLOOD STOPPED\n\n %s\n\n %s", why, where);
    fflush(stdout);
    if (tone_id >= 0) soundKill(tone_id);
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
// ---- frame and controls ----

u32 nds_frame(void) {
    swiWaitForVBlank();
    oamUpdate(&oamMain);
    if (tone_id >= 0 && --tone_frames == 0) {
        soundKill(tone_id);
        tone_id = -1;
    }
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

// ---- bottom screen: bitmap sprites ----

static SpriteSize sprite_size(u32 w, u32 h) {
    switch (w << 8 | h) {
        case 8 << 8 | 8: return SpriteSize_8x8;
        case 16 << 8 | 16: return SpriteSize_16x16;
        case 32 << 8 | 32: return SpriteSize_32x32;
        case 64 << 8 | 64: return SpriteSize_64x64;
        case 16 << 8 | 8: return SpriteSize_16x8;
        case 32 << 8 | 8: return SpriteSize_32x8;
        case 32 << 8 | 16: return SpriteSize_32x16;
        case 64 << 8 | 32: return SpriteSize_64x32;
        case 8 << 8 | 16: return SpriteSize_8x16;
        case 8 << 8 | 32: return SpriteSize_8x32;
        case 16 << 8 | 32: return SpriteSize_16x32;
        default: return SpriteSize_32x64; // the asset step refuses every other size
    }
}

void nds_hide(u32 slot) {
    if (slot < SPRITES) oamClearSprite(&oamMain, slot);
}

void nds_draw(u32 slot, u32 image, s32 x, s32 y) {
    if (slot >= SPRITES) return;
    if (image >= nds_asset_count) return nds_hide(slot);
    const NdsAsset *a = &nds_assets[image];
    // OAM coordinates wrap, so a sprite that is fully outside has to be hidden.
    if (x <= -(s32)a->w || x >= SCREEN_WIDTH || y <= -(s32)a->h || y >= SCREEN_HEIGHT) return nds_hide(slot);
    oamSet(&oamMain, slot, x, y, 0, 15, sprite_size(a->w, a->h), SpriteColorFormat_Bmp, gfx[image], -1,
           false, false, false, false, false);
}

void nds_backdrop(u32 rgb15) { BG_PALETTE[0] = rgb15; }

static void load_assets(void) {
    if (nds_asset_count > MAX_ASSETS) stop("more than 256 images", "");
    for (u32 i = 0; i < nds_asset_count; i++) {
        const NdsAsset *a = &nds_assets[i];
        gfx[i] = oamAllocateGfx(&oamMain, sprite_size(a->w, a->h), SpriteColorFormat_Bmp);
        if (!gfx[i]) stop("images do not fit in 128 KB", "");
        // VRAM ignores 8-bit writes, so copy halfwords.
        for (u32 p = 0; p < (u32)a->w * a->h; p++) gfx[i][p] = nds_asset_pixels[a->offset + p];
    }
}

// ---- top screen: text ----

void nds_print(u32 row, u32 col, const u8 *text, u32 len) {
    if (row >= 24 || col >= 32) return;
    u32 room = 32 - col;
    if (row == 23) room--; // filling the last cell would scroll the screen
    consoleSetCursor(top, col, row);
    for (u32 i = 0; i < len && i < room; i++) putchar(text[i] >= 32 && text[i] < 127 ? text[i] : '?');
    fflush(stdout);
}
void nds_clear(void) { consoleClear(); }

// ---- sound ----

void nds_tone(u32 hz, u32 ms) {
    if (tone_id >= 0) soundKill(tone_id);
    tone_id = soundPlayPSG(DutyCycle_50, hz > 65535 ? 65535 : hz, 80, 64);
    tone_frames = ms * 60 / 1000 + 1;
}

// ---- save file ----

static bool card_ready(void) {
    static int state; // 0 unknown, 1 ready, 2 missing
    if (!state) state = fatInitDefault() ? 1 : 2;
    return state == 1;
}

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

int main(int argc, char **argv) {
    defaultExceptionHandler();
    powerOn(POWER_ALL_2D);
    lcdMainOnBottom();
    videoSetMode(MODE_0_2D);
    vramSetBankA(VRAM_A_MAIN_SPRITE);
    oamInit(&oamMain, SpriteMapping_Bmp_1D_128, false);
    top = consoleDemoInit();
    soundEnable();
    load_assets();
    int code = blood_main(argc, argv, NULL);
    consoleSetCursor(top, 1, 22);
    printf("program ended (%d)", code);
    fflush(stdout);
    while (1) nds_frame();
}
