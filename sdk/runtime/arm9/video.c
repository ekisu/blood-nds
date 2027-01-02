// Sprites, tile layers, text and the canvas, on both screens.
//
// Video memory, the same all the time so features do not fight over it:
//   A bottom sprites   E bottom layers and text   B canvas or 3D textures   F, G 3D palettes
//   D top sprites      C top layers and text
// B also has the bottom screen's layer 2 when it turns or has many colors; the top's is in C at 64K.
// In E and C: maps for three layers at 0, text map at 12K, layer tiles at 16K, font at 48K.
// The top screen's canvas takes C from 32K on, so its font moves to 16K and it has no layers.
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "pixels.h"
#include "runtime.h"

#define SPRITES 128
#define MATRICES 32
#define LAYERS 3
#define LAYER_TILES 1024

static PrintConsole consoles[2];
static OamState *const oams[2] = {&oamMain, &oamSub};
static u16 **gfx[2]; // where each image is in video memory, if it is
#define UNITS 1024 // of 128 bytes of sprite memory
static u32 taken[2][UNITS / 32];
static s16 shown[2][SPRITES]; // the image in each slot, or -1
static u32 *used_at[2]; // the last frame each image was on the screen
static u8 *kept[2];
static u32 turn = 1;
static s8 matrix_of[2][SPRITES]; // -1 when the slot does not turn or grow
static u32 matrices_used[2];
bool space_on, canvas_on[2], lines_on;
static bool canvas_split[2]; // it is scrolled down, so two layers show it

void set_main_mode(void) {
    u32 layers = REG_DISPCNT & (DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE);
    u32 sprites = REG_DISPCNT & (DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D | DISPLAY_SPR_1D_BMP | DISPLAY_SPR_1D_SIZE_256 | DISPLAY_SPR_1D_BMP_SIZE_256);
    if (canvas_split[BOTTOM]) sprites |= DISPLAY_WIN0_ON | DISPLAY_WIN1_ON;
    u32 mode = canvas_split[BOTTOM] ? MODE_5_2D : canvas_on[BOTTOM] || layer_2_flat() ? (space_on ? MODE_3_3D : MODE_3_2D) : (space_on ? MODE_0_3D : MODE_0_2D);
    REG_DISPCNT = mode | layers | sprites | DISPLAY_BG0_ACTIVE;
}

void video_init(void) {
    powerOn(POWER_ALL_2D);
    lcdMainOnBottom();
    videoSetMode(MODE_0_2D);
    videoSetModeSub(MODE_0_2D);
    vramSetBankA(VRAM_A_MAIN_SPRITE);
    vramSetBankE(VRAM_E_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    vramSetBankD(VRAM_D_SUB_SPRITE);
    dmaFillWords(0, BG_GFX, 0x10000);
    dmaFillWords(0, BG_GFX_SUB, 0x10000);
    for (int s = 0; s < 2; s++) {
        oamInit(oams[s], SpriteMapping_Bmp_1D_128, false);
        memset(matrix_of[s], -1, SPRITES);
        gfx[s] = calloc(nds_image_count + 1, sizeof(u16 *));
        used_at[s] = calloc(nds_image_count + 1, sizeof(u32));
        kept[s] = calloc(nds_image_count + 1, 1);
        memset(shown[s], -1, sizeof(shown[s]));
        consoleInit(&consoles[s], 0, BgType_Text4bpp, BgSize_T_256x256, 6, 3, s == BOTTOM, true);
        dmaCopy(nds_sprite_palettes, s == BOTTOM ? SPRITE_PALETTE : SPRITE_PALETTE_SUB, nds_sprite_palette_count * 32);
    }
    // What a ghost sprite mixes with: everything behind it, half and half until nds_ghost_alpha.
    REG_BLDCNT = REG_BLDCNT_SUB = 0x3F00;
    REG_BLDALPHA = REG_BLDALPHA_SUB = 8 | 8 << 8;
}

// ---- sprites ----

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

// ---- sprite memory ----
//
// An image takes video memory on a screen from the first time it shows there. When the 128 KB are
// full, the images that no slot shows and nds.Memory does not keep make room, the oldest first.


static bool deep(const NdsImage *a) { return a->palette < 0; }
static u32 units(const NdsImage *a) { u32 n = a->w * a->h * (deep(a) ? 4 : 1) / 256; return n ? n : 1; }
static u32 unit_of(int s, u32 image) { return ((u32)gfx[s][image] - (u32)(s == BOTTOM ? SPRITE_GFX : SPRITE_GFX_SUB)) / 128; }

static void mark(int s, u32 at, u32 n, bool on) {
    for (u32 i = at; i < at + n; i++) taken[s][i / 32] = on ? taken[s][i / 32] | BIT(i % 32) : taken[s][i / 32] & ~BIT(i % 32);
}
// Sizes are powers of two and a block starts at a multiple of its size, so big ones always pack.
static bool take(int s, u32 image) {
    u32 n = units(&nds_images[image]);
    for (u32 at = 0; at < UNITS; at += n) {
        u32 i = at;
        if (n >= 32) { while (i < at + n && !taken[s][i / 32]) i += 32; }
        else if (taken[s][at / 32] == 0xFFFFFFFF) continue;
        else while (i < at + n && !(taken[s][i / 32] & BIT(i % 32))) i++;
        if (i < at + n) continue;
        mark(s, at, n, true);
        gfx[s][image] = (s == BOTTOM ? SPRITE_GFX : SPRITE_GFX_SUB) + at * 64;
        return true;
    }
    return false;
}
static void copy_image(int s, u32 image) {
    // Video memory ignores 8-bit writes, so copy words.
    const NdsImage *a = &nds_images[image];
    const u32 *from = a->pixels;
    vu32 *to = (vu32 *)gfx[s][image];
    for (u32 n = a->w * a->h * (deep(a) ? 4 : 1) / 8, i = 0; i < n; i++) to[i] = from[i];
}

static bool in_use(int s, u32 image) {
    if (kept[s][image]) return true;
    for (int i = 0; i < SPRITES; i++) if (shown[s][i] == (s32)image) return true;
    return false;
}
// The screen still shows what the last frame had, so those images go last.
static bool make_room(int s) {
    s32 oldest = -1;
    for (u32 i = 0; i < nds_image_count; i++)
        if (gfx[s][i] && (oldest < 0 || used_at[s][i] < used_at[s][oldest]) && !in_use(s, i)) oldest = i;
    if (oldest < 0) return false;
    mark(s, unit_of(s, oldest), units(&nds_images[oldest]), false);
    gfx[s][oldest] = NULL;
    return true;
}
// Everything left is in use but the free parts are too small: put it all in order.
static bool pack(int s, u32 wanted) {
    u32 total = units(&nds_images[wanted]);
    for (u32 i = 0; i < nds_image_count; i++) if (gfx[s][i]) total += units(&nds_images[i]);
    if (total > UNITS) return false;
    memset(taken[s], 0, sizeof(taken[s]));
    for (u32 n = 64; n; n /= 2)
        for (u32 i = 0; i < nds_image_count; i++)
            if ((gfx[s][i] || i == wanted) && units(&nds_images[i]) == n && take(s, i)) copy_image(s, i);
    for (int i = 0; i < SPRITES; i++)
        if (shown[s][i] >= 0) {
            const NdsImage *a = &nds_images[shown[s][i]];
            oamSetGfx(oams[s], i, sprite_size(a->w, a->h), deep(a) ? SpriteColorFormat_Bmp : SpriteColorFormat_16Color, gfx[s][shown[s][i]]);
        }
    return true;
}
static u16 *load_image(int s, u32 image) {
    if (gfx[s][image]) return gfx[s][image];
    while (!take(s, image))
        if (!make_room(s)) return pack(s, image) ? gfx[s][image] : NULL;
    copy_image(s, image);
    used_at[s][image] = turn;
    return gfx[s][image];
}
u32 nds_keep_image(u32 s, u32 image) {
    if (s > 1 || image >= nds_image_count || kept[s][image] == 255 || !load_image(s, image)) return 0;
    kept[s][image]++;
    return 1;
}
void nds_leave_image(u32 s, u32 image) { if (s <= 1 && image < nds_image_count && kept[s][image]) kept[s][image]--; }

static void free_matrix(int s, u32 slot) {
    if (matrix_of[s][slot] >= 0) matrices_used[s] &= ~BIT(matrix_of[s][slot]);
    matrix_of[s][slot] = -1;
}

void nds_hide(u32 screen, u32 slot) {
    if (slot >= SPRITES || screen > 1) return;
    free_matrix(screen, slot);
    shown[screen][slot] = -1;
    oamClearSprite(oams[screen], slot);
}

// flags: 1 flip x, 2 flip y, 4 ghost, bits 4-5 how many front layers it is behind
void nds_sprite(u32 screen, u32 slot, u32 image, s32 x, s32 y, u32 flags, s32 degrees, u32 scale) {
    if (slot >= SPRITES || screen > 1) return;
    if (image >= nds_image_count || scale == 0) return nds_hide(screen, slot);
    const NdsImage *a = &nds_images[image];
    bool turned = degrees % 360 != 0 || scale != 256;
    s32 left = x, up = y, w = a->w, h = a->h;
    if (turned) { left -= w / 2; up -= h / 2; w *= 2; h *= 2; } // drawn in a box twice as big
    // Coordinates wrap, so a sprite that is fully outside has to be hidden.
    if (left <= -w || left >= SCREEN_WIDTH || up <= -h || up >= SCREEN_HEIGHT) return nds_hide(screen, slot);
    int m = matrix_of[screen][slot];
    if (turned && m < 0) {
        for (m = 0; m < MATRICES && matrices_used[screen] & BIT(m); m++) {}
        if (m == MATRICES) stop("more than 32 turned or", "scaled sprites on one screen");
        matrices_used[screen] |= BIT(m);
        matrix_of[screen][slot] = m;
    } else if (!turned) {
        free_matrix(screen, slot);
        m = -1;
    }
    if (turned) {
        int inverse = 65536 / (int)scale;
        int fx = flags & 1 ? -inverse : inverse, fy = flags & 2 ? -inverse : inverse;
        oamRotateScale(oams[screen], m, degreesToAngle(-(degrees % 360)), fx, fy);
    }
    bool bmp = deep(a), ghost = flags & 4;
    if (shown[screen][slot] != (s32)image) {
        shown[screen][slot] = -1; // what was here may make room
        if (!load_image(screen, image)) stop("the sprites in use do not", screen == BOTTOM ? "fit in the bottom screen's\n 128 KB" : "fit in the top screen's\n 128 KB");
        shown[screen][slot] = image;
    }
    u32 behind = flags >> 4 & 3;
    oamSet(oams[screen], slot, left, up, behind ? behind + 1 > 3 ? 3 : behind + 1 : 1, bmp ? (ghost ? 7 : 15) : a->palette,
           sprite_size(a->w, a->h), bmp ? SpriteColorFormat_Bmp : SpriteColorFormat_16Color, gfx[screen][image],
           m, turned, false, !turned && flags & 1, !turned && flags & 2, false);
    if (!bmp && ghost) oamSetBlendMode(oams[screen], slot, SpriteMode_Blended);
}

void nds_fade(u32 screen, s32 level) { setBrightness(screen == BOTTOM ? 1 : 2, level < -16 ? -16 : level > 16 ? 16 : level); }

// How much of the ghosts shows, of 16; more counts as 16, as C does not have nds.GhostLevel. The sprites of 15-bit colors have theirs in nds_sprite instead.
void nds_ghost_alpha(u32 screen, u32 level) {
    if (screen > 1) return;
    if (level > 16) level = 16;
    *(screen == BOTTOM ? &REG_BLDALPHA : &REG_BLDALPHA_SUB) = level | (16 - level) << 8;
}

// ---- text ----

void text_put(int screen, u32 row, u32 col, const char *text, u32 len) {
    if (row >= 24 || col >= 32) return;
    u32 room = 32 - col;
    if (row == 23) room--; // filling the last cell would scroll the screen
    PrintConsole *old = consoleSelect(&consoles[screen]);
    consoleSetCursor(&consoles[screen], col, row);
    for (u32 i = 0; i < len && i < room; i++) putchar(text[i] >= 32 && text[i] < 127 ? text[i] : '?');
    fflush(stdout);
    consoleSelect(old);
}
void nds_print(u32 screen, u32 row, u32 col, const char *text, u32 len) {
    if (screen == TOP || (screen == BOTTOM && !space_on)) text_put(screen, row, col, text, len);
}
void nds_clear(u32 screen) {
    if (screen > 1) return;
    PrintConsole *old = consoleSelect(&consoles[screen]);
    consoleClear();
    consoleSelect(old);
}
void ui_console_font(const u8 **gfx, u32 *bpp, u32 *first, u32 *count) {
    const ConsoleFont *f = &consoleGetDefault()->font;
    *gfx = f->gfx; *bpp = f->bpp; *first = f->asciiOffset; *count = f->numChars;
}
void crash_screen(void) {
    setBrightness(3, 0);
    bool windows = REG_DISPCNT_SUB & (DISPLAY_WIN0_ON | DISPLAY_WIN1_ON); // a canvas scrolled down
    REG_DISPCNT_SUB &= ~(DISPLAY_WIN0_ON | DISPLAY_WIN1_ON);
    if ((REG_DISPCNT_SUB & 7) == 5 && !windows) { // nds.Surface had this screen
        videoSetModeSub(MODE_0_2D);
        dmaFillWords(0, BG_GFX_SUB, 0x10000);
        consoleInit(&consoles[TOP], 0, BgType_Text4bpp, BgSize_T_256x256, 6, 3, false, true);
    }    REG_DISPCNT_SUB &= ~(DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_SPR_ACTIVE);
    consoleSelect(&consoles[TOP]);
    consoleClear();
    BG_PALETTE_SUB[0] = RGB15(12, 0, 0);
}

// ---- tile layers ----

// A layer's map can be any size. The screen holds a 64x32 window of it that wraps around, and each
// frame rewrites the part in view when that moved to other tiles. Past its edges a map repeats.
typedef struct {
    const NdsBackground *bg;
    u16 *map; // the game's own copy, once it changes a tile
    s32 x, y, tx, ty;
    u16 first_tile, first_palette;
    s8 *bent; // how far each row of the screen moves sideways
    s16 angle;
    u16 scale;
    bool dirty, flat;
} Layer;
static Layer layers[2][LAYERS];
bool layer_2_flat(void) { return layers[BOTTOM][2].flat; }
static s32 wrap(s32 a, s32 n) { a %= n; return a < 0 ? a + n : a; }
static u16 tiles_used[2] = {1, 1}, palettes_used[2]; // tile 0 is blank

// ---- colors in place of those of the pictures ----

// Sprites with a palette and tile layers keep their colors in palette memory. nds.Palette changes only
// that copy, and always starts from the colors in the ROM, so one list never adds to another.
#define CHAINS 64
typedef struct { u16 from, to; u32 next; } Swap; // next, as in chains, counts from 1; 0 ends
static Swap *swaps[2];
static u32 swap_count[2], chains[2][CHAINS];
static bool swaps_changed[2];
static u32 chain_of(u32 color) { return (color ^ color >> 5 ^ color >> 10) % CHAINS; }

static u16 color_now(int s, u16 color) {
    for (u32 i = chains[s][chain_of(color)]; i; i = swaps[s][i - 1].next) if (swaps[s][i - 1].from == color) return swaps[s][i - 1].to;
    return color;
}
static void background_colors(int s, const Layer *l) {
    u16 *palette = (s == BOTTOM ? BG_PALETTE : BG_PALETTE_SUB) + l->first_palette * 16;
    for (u32 p = 0; p < l->bg->palette_count; p++)
        for (int c = 1; c < 15; c++) palette[p * 16 + c] = color_now(s, l->bg->palettes[p * 16 + c]); // 0 and 15 are the backdrop and text
}
static void palette_frame(int s) {
    if (!swaps_changed[s]) return;
    swaps_changed[s] = false;
    u16 *sprites = s == BOTTOM ? SPRITE_PALETTE : SPRITE_PALETTE_SUB;
    for (u32 i = 0; i < nds_sprite_palette_count * 16; i++) if (i % 16) sprites[i] = color_now(s, nds_sprite_palettes[i]); // 0 is see-through
    for (int i = 0; i < LAYERS; i++) if (layers[s][i].bg) background_colors(s, &layers[s][i]);
}
// From the next frame on, `to[i]` shows in place of `from[i]`. It keeps its own copy of both.
void nds_palette_replace(u32 s, const u16 *from, u32 count, const u16 *to, u32 to_count) {
    if (s > 1) return;
    if (to_count < count) count = to_count;
    if (!count && !swap_count[s]) return;
    if (count != swap_count[s]) {
        free(swaps[s]);
        swaps[s] = count ? malloc(count * sizeof(Swap)) : NULL;
        if (count && !swaps[s]) stop("out of memory", "replacing colors");
        swap_count[s] = count;
    }
    memset(chains[s], 0, sizeof(chains[s]));
    for (u32 i = count; i--;) { // backwards, so the first of two equal colors is found first
        u32 color = from[i] & 0x7FFF, *chain = &chains[s][chain_of(color)];
        swaps[s][i] = (Swap){color, to[i] & 0x7FFF, *chain};
        *chain = i + 1;
    }
    swaps_changed[s] = true;
}

static bool place(int s, Layer *l) {
    // Another layer may already hold the same picture.
    for (int i = 0; i < LAYERS; i++) {
        Layer *o = &layers[s][i];
        if (o != l && o->bg == l->bg && o->first_tile) {
            l->first_tile = o->first_tile;
            l->first_palette = o->first_palette;
            return true;
        }
    }
    if (tiles_used[s] + l->bg->tile_count > LAYER_TILES || palettes_used[s] + l->bg->palette_count > 16) return false;
    l->first_tile = tiles_used[s];
    l->first_palette = palettes_used[s];
    tiles_used[s] += l->bg->tile_count;
    palettes_used[s] += l->bg->palette_count;
    u16 *gfx_base = s == BOTTOM ? BG_GFX : BG_GFX_SUB;
    if (l->bg->tile_count) dmaCopyWords(3, l->bg->tiles, gfx_base + 0x2000 + l->first_tile * 16, l->bg->tile_count * 32);
    background_colors(s, l);
    return true;
}

static vu32 *display(int s) { return s == BOTTOM ? &REG_DISPCNT : &REG_DISPCNT_SUB; }

// ---- layer 2 as one 256x256 picture of 8-bit pixels: it can turn, and mix any of 224 colors ----

static u16 *const flat_gfx[2] = {[BOTTOM] = (u16 *)0x06020000, [TOP] = (u16 *)0x06210000}; // B, and the free half of C

// Shows layer 2 as tiles or as that picture, whichever it is now.
static void set_layer_2(int s) {
    bool flat = layers[s][2].flat;
    if (s == BOTTOM) {
        if (flat) {
            if (space_on) stop("3D and layers that turn", "or have many colors share\n memory: use one of them");
            vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
        }
        set_main_mode();
    } else REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~7) | (flat ? 3 : 0);
    const NdsBackground *bg = layers[s][2].bg;
    bool repeats = bg && 32 % bg->w == 0 && 32 % bg->h == 0;
    (s == BOTTOM ? &REG_BG0CNT : &REG_BG0CNT_SUB)[3] = !flat
        ? BG_64x32 | BG_COLOR_16 | BG_MAP_BASE(4) | BG_TILE_BASE(1) | BG_PRIORITY(3)
        : BG_BMP8_256x256 | BG_BMP_BASE(s == BOTTOM ? 8 : 4) | (repeats ? BG_WRAP_ON : 0) | BG_PRIORITY(3);
}
static void flatten(int s) {
    const Layer *l = &layers[s][2];
    const NdsBackground *bg = l->bg;
    const u16 *map = l->map ? l->map : bg->map;
    bool repeats = 32 % bg->w == 0 && 32 % bg->h == 0;
    for (u32 cell = 0; cell < 32 * 32; cell++) {
        vu32 *to = (vu32 *)flat_gfx[s] + (cell >> 5) * 512 + (cell & 31) * 2;
        u32 x = cell & 31, y = cell >> 5;
        bool there = repeats || (x < bg->w && y < bg->h);
        x %= bg->w;
        y %= bg->h;
        u32 t = there && map ? map[y * bg->w + x] : 0, n = t & 0x3FF, color = l->first_palette * 16 + (t >> 12) * 16;
        for (u32 row = 0; row < 8; row++, to += 64) {
            union { u8 at[8]; u32 word[2]; } px = {0};
            if (there && bg->pixels) {
                const u8 *from = bg->pixels + (y * 8 + row) * bg->w * 8 + x * 8;
                for (int i = 0; i < 8; i++) px.at[i] = from[i] ? from[i] + color : 0;
            } else if (n) {
                u32 line = bg->tiles[(n - 1) * 8 + (t & BIT(11) ? 7 - row : row)];
                for (int i = 0; i < 8; i++, line >>= 4) if (line & 15) px.at[t & BIT(10) ? 7 - i : i] = color + (line & 15);
            }
            to[0] = px.word[0];
            to[1] = px.word[1];
        }
    }
}
// Around the middle of the screen; `scale` is 256 for the real size.
void nds_layer_turn(u32 s, s32 degrees, u32 scale) {
    if (s > 1 || !layers[s][2].bg) return;
    Layer *l = &layers[s][2];
    l->angle = degrees % 360;
    l->scale = scale < 16 ? 16 : scale > 4096 ? 4096 : scale;
    bool flat = l->bg->pixels || l->angle || l->scale != 256;
    if (flat == l->flat) return;
    if (flat && (l->bg->w > 32 || l->bg->h > 32)) stop("a layer that turns", "takes a picture of up to\n 256x256");
    l->flat = l->dirty = flat;
    if (!flat) l->dirty = true;
    set_layer_2(s);
}
static void flat_frame(int s) {
    Layer *l = &layers[s][2];
    if (l->dirty) flatten(s);
    l->dirty = false;
    s32 angle = degreesToAngle(l->angle), c = cosLerp(angle) * 16 / l->scale, d = sinLerp(angle) * 16 / l->scale;
    s32 x = (wrap(l->x, l->bg->w * 8) + 128) * 256 - c * 128 - d * 96, y = (wrap(l->y, l->bg->h * 8) + 96) * 256 + d * 128 - c * 96;
    if (s == BOTTOM) { REG_BG3PA = c; REG_BG3PB = d; REG_BG3PC = -d; REG_BG3PD = c; REG_BG3X = x; REG_BG3Y = y; }
    else { REG_BG3PA_SUB = c; REG_BG3PB_SUB = d; REG_BG3PC_SUB = -d; REG_BG3PD_SUB = c; REG_BG3X_SUB = x; REG_BG3Y_SUB = y; }
}

void nds_layer_hide(u32 s, u32 layer) {
    if (s > 1 || layer >= LAYERS) return;
    Layer *l = &layers[s][layer];
    free(l->map);
    free(l->bent);
    bool flat = l->flat;
    memset(l, 0, sizeof(*l));
    if (flat) set_layer_2(s);
    if (!(layer == 2 && canvas_on[s])) *display(s) &= ~(DISPLAY_BG1_ACTIVE << layer);
}

void nds_layer_show(u32 s, u32 layer, u32 background) {
    if (s > 1 || layer >= LAYERS || background >= nds_background_count) return;
    if (nds_backgrounds[background].pixels && layer != 2) stop("a picture with many colors", "goes on layer 2 only");
    if (s == BOTTOM && layer == 2 && canvas_on[s]) stop("layer 2 is under the canvas", "");
    if (s == BOTTOM && layer == 1 && canvas_split[s]) stop("a canvas that scrolls down", "takes the place of layer 1\n on the bottom screen");
    if (s == TOP && canvas_on[s]) stop("the top screen's layers and", "canvas share memory: use\n one of them");
    nds_layer_hide(s, layer);
    Layer *l = &layers[s][layer];
    l->bg = &nds_backgrounds[background];
    if (!place(s, l)) {
        // Full: drop pictures no layer shows any more and load the rest again.
        tiles_used[s] = 1;
        palettes_used[s] = 0;
        for (int i = 0; i < LAYERS; i++) layers[s][i].first_tile = 0;
        for (int i = 0; i < LAYERS; i++)
            if (layers[s][i].bg) {
                if (!place(s, &layers[s][i])) stop("backgrounds do not fit", "a screen has 1024 tiles\n and 16 palettes");
                layers[s][i].dirty = true;
            }
    }
    l->dirty = true;
    l->scale = 256;
    l->flat = l->bg->pixels != NULL;
    if (layer == 2) set_layer_2(s);
    else (s == BOTTOM ? &REG_BG0CNT : &REG_BG0CNT_SUB)[layer + 1] = BG_64x32 | BG_COLOR_16 | BG_MAP_BASE(layer * 2) | BG_TILE_BASE(1) | BG_PRIORITY(layer + 1);
    *display(s) |= DISPLAY_BG1_ACTIVE << layer;
}

void nds_layer_scroll(u32 s, u32 layer, s32 x, s32 y) {
    if (s > 1 || layer >= LAYERS) return;
    layers[s][layer].x = x;
    layers[s][layer].y = y;
}

// 0 is an empty tile; other values only mean something to nds_tile_set.
u32 nds_tile(u32 s, u32 layer, s32 x, s32 y) {
    if (s > 1 || layer >= LAYERS || !layers[s][layer].bg) return 0;
    const Layer *l = &layers[s][layer];
    if (l->bg->pixels) return 0;
    return (l->map ? l->map : l->bg->map)[wrap(y, l->bg->h) * l->bg->w + wrap(x, l->bg->w)];
}
void nds_tile_set(u32 s, u32 layer, s32 x, s32 y, u32 tile) {
    if (s > 1 || layer >= LAYERS || !layers[s][layer].bg) return;
    Layer *l = &layers[s][layer];
    if ((tile & 0x3FF) > l->bg->tile_count || (tile >> 12 & 15) >= l->bg->palette_count) return;
    u32 size = l->bg->w * l->bg->h * 2;
    if (!l->map) {
        l->map = malloc(size);
        if (!l->map) stop("out of memory", "changing a tile");
        memcpy(l->map, l->bg->map, size);
    }
    l->map[wrap(y, l->bg->h) * l->bg->w + wrap(x, l->bg->w)] = tile;
    l->dirty = true;
}

static void layer_frame(int s, int i) {
    Layer *l = &layers[s][i];
    if (!l->bg) return;
    if (l->flat) return flat_frame(s);
    bg_scroll *offset = s == BOTTOM ? BG_OFFSET : BG_OFFSET_SUB;
    offset[i + 1].x = l->x & 511;
    offset[i + 1].y = l->y & 255;
    s32 tx = (l->x >> 3) - (l->bent ? 15 : 0), ty = l->y >> 3, wide = l->bent ? 64 : 33;
    if (!l->dirty && tx == l->tx && ty == l->ty) return;
    l->tx = tx;
    l->ty = ty;
    l->dirty = false;
    u16 *to = (s == BOTTOM ? BG_GFX : BG_GFX_SUB) + i * 0x800;
    const u16 *map = l->map ? l->map : l->bg->map;
    s32 w = l->bg->w, my = wrap(ty, l->bg->h), left = wrap(tx, w);
    for (s32 y = 0; y < 25; y++) {
        const u16 *row = map + my * w;
        s32 mx = left;
        for (s32 x = tx; x < tx + wide; x++) {
            u32 t = row[mx];
            if (t & 0x3FF) t = (t & 0xC00) | (((t & 0x3FF) - 1 + l->first_tile) & 0x3FF) | ((t >> 12) + l->first_palette) << 12;
            to[(x & 32 ? 0x400 : 0) + ((ty + y) & 31) * 32 + (x & 31)] = t;
            if (++mx == w) mx = 0;
        }
        if (++my == l->bg->h) my = 0;
    }
}

// ---- effects that change from one row of the screen to the next ----

// Where the four layers of each row are, which a DMA channel per screen hands over between rows.
typedef struct { bg_scroll layer[4]; } Row;
static Row *rows[2][2]; // one to fill while the other shows
static const Row *showing[2];
static u32 filling[2];
static u16 backdrops[2][192], next_backdrops[2][192];
static bool backdrop_rows[2], backdrop_changed[2];

static void start_rows(int s) {
    int channel = 1 + s;
    // One that repeats is not stopped with a plain 0: if it starts at that moment, the console can hang.
    if (REG_DMA_CR(channel) & DMA_ENABLE) dmaStopSafe(channel);
    if (!showing[s]) return;
    bg_scroll *offset = s == BOTTOM ? BG_OFFSET : BG_OFFSET_SUB;
    for (int i = 0; i < 4; i++) offset[i] = showing[s][0].layer[i];
    REG_DMA_SRC(channel) = (u32)&showing[s][1];
    REG_DMA_DEST(channel) = (u32)offset;
    REG_DMA_CR(channel) = DMA_ENABLE | DMA_REPEAT | DMA_32_BIT | DMA_START_HBL | DMA_DST_RESET | 4;
}
static vu32 screens;
u32 frame_count(void) { return screens; }
void video_vblank(void) { screens++; start_rows(TOP); start_rows(BOTTOM); }

static void rows_frame(int s) {
    bool bends = false;
    for (int i = 0; i < LAYERS; i++) bends |= layers[s][i].bent != NULL;
    const Row *next = NULL;
    if (bends) {
        filling[s] ^= 1;
        Row **room = &rows[s][filling[s]];
        if (!*room) *room = memalign(32, 193 * sizeof(Row));
        if (!*room) stop("out of memory", "bending a layer");
        memset((*room)[0].layer, 0, 193 * sizeof(Row));
        for (int i = 0; i < LAYERS; i++) {
            const Layer *l = &layers[s][i];
            for (int y = 0; y < 193; y++) (*room)[y].layer[i + 1] = (bg_scroll){(l->x + (l->bent ? l->bent[y < 192 ? y : 191] : 0)) & 511, l->y & 255};
        }
        DC_FlushRange(*room, 193 * sizeof(Row));
        next = *room;
    }
    if (next || showing[s]) {
        int old = enterCriticalSection();
        showing[s] = next;
        if (REG_VCOUNT >= 192 && REG_VCOUNT < 260) start_rows(s); // if not, the next vertical blank does it
        leaveCriticalSection(old);
    }
    lines_on = showing[0] || showing[1];
    if (backdrop_changed[s]) memcpy(backdrops[s], next_backdrops[s], sizeof(backdrops[s]));
    backdrop_changed[s] = false;
}
// Each row of the screen moves sideways on its own. None makes the layer straight.
void nds_layer_bend(u32 s, u32 layer, const s32 *shifts, u32 count) {
    if (s > 1 || layer >= LAYERS || !layers[s][layer].bg) return;
    Layer *l = &layers[s][layer];
    if (!count) {
        l->dirty |= l->bent != NULL;
        free(l->bent);
        l->bent = NULL;
        return;
    }
    if (!l->bent) {
        l->bent = malloc(192);
        if (!l->bent) stop("out of memory", "bending a layer");
        l->dirty = true;
    }
    for (u32 y = 0; y < 192; y++) {
        s32 by = y < count ? shifts[y] : 0;
        l->bent[y] = by < -120 ? -120 : by > 120 ? 120 : by;
    }
}

static void between_rows(void) {
    u32 y = REG_VCOUNT + 1;
    if (y == 263) y = 0;
    if (y >= 192) return;
    if (backdrop_rows[BOTTOM]) BG_PALETTE[0] = backdrops[BOTTOM][y];
    if (backdrop_rows[TOP]) BG_PALETTE_SUB[0] = backdrops[TOP][y];
}
void nds_backdrop_rows(u32 s, const u16 *colors, u32 count) {
    if (s > 1) return;
    backdrop_rows[s] = count > 0;
    if (count) {
        for (u32 y = 0; y < 192; y++) next_backdrops[s][y] = colors[y < count ? y : count - 1];
        backdrop_changed[s] = true;
    }
    if (backdrop_rows[0] || backdrop_rows[1]) {
        irqSet(IRQ_HBLANK, between_rows);
        irqEnable(IRQ_HBLANK);
    } else irqDisable(IRQ_HBLANK);
}
void nds_backdrop(u32 s, u32 rgb15) {
    if (s > 1) return;
    nds_backdrop_rows(s, NULL, 0);
    (s == BOTTOM ? BG_PALETTE : BG_PALETTE_SUB)[0] = rgb15;
}
// ---- canvas: 256x192 pixels of 15-bit color, in place of the bottom screen's layer 2 or of all the
// top screen's layers ----
//
// Drawing goes to a copy in memory, which is also faster to write. Between two pictures of the
// screen, the rows that changed go out, so it never shows half a drawing.

static u16 *const canvas[2] = {[BOTTOM] = (u16 *)0x06020000, [TOP] = (u16 *)0x06208000};
static u16 *sheet[2];
static u32 changed[2][6]; // one bit per row
static u16 parts[2][192]; // and one for each 16 pixels of it, which are 32 bytes: a line of the cache
static s32 scroll_x[2], scroll_y[2];
static bool scrolls[2]; // it moved since the last frame

// The font's tiles are at 48K, or at 16K when the canvas needs that place.
static void move_top_font(bool low) {
    u16 *high_tiles = BG_GFX_SUB + 0x6000, *low_tiles = BG_GFX_SUB + 0x2000;
    dmaCopyWords(3, low ? high_tiles : low_tiles, low ? low_tiles : high_tiles, 0x2000);
    REG_BG0CNT_SUB = (REG_BG0CNT_SUB & ~BG_TILE_BASE(15)) | BG_TILE_BASE(low ? 1 : 3);
}

// Show the canvas from this point on; what leaves at one side comes back at the other.
void nds_canvas_scroll(u32 s, s32 x, s32 y) {
    if (s > 1 || !canvas_on[s]) return;
    x = wrap(x, SCREEN_WIDTH);
    y = wrap(y, SCREEN_HEIGHT);
    if (x == scroll_x[s] && y == scroll_y[s]) return;
    if (y && s == BOTTOM && layers[s][1].bg) stop("a canvas that scrolls down", "takes the place of layer 1\n on the bottom screen");
    scroll_x[s] = x;
    scroll_y[s] = y;
    scrolls[s] = true;
}
// The canvas has 192 rows and the hardware wraps at 256, so two layers show it: layer 3 from the row at the
// top of the screen to the last one, and layer 2, below that, from the first. Windows say which one shows where.
// There is nothing to do for each row, so nothing can come late.
static void move_canvas(int s) {
    if (!scrolls[s]) return;
    scrolls[s] = false;
    s32 x = scroll_x[s] * 256, y = scroll_y[s];
    bool split = y != 0;
    vu16 *control = s == BOTTOM ? &REG_BG0CNT : &REG_BG0CNT_SUB;
    if (split) {
        // A window is at most 255 wide, so two halves make a whole one; 0 on the right is the edge.
        u16 above = 0x3F & ~BIT(2), below = 0x3F & ~BIT(3); // all but the other layer
        control[2] = control[3];
        if (s == BOTTOM) {
            REG_BG2PA = 256; REG_BG2PB = 0; REG_BG2PC = 0; REG_BG2PD = 256;
            REG_BG2X = x; REG_BG2Y = (y - 192) * 256;
            WIN0_X0 = 0; WIN0_X1 = 128; WIN1_X0 = 128; WIN1_X1 = 0;
            WIN0_Y0 = WIN1_Y0 = 0; WIN0_Y1 = WIN1_Y1 = 192 - y;
            WIN_IN = above << 8 | above; WIN_OUT = below;
        } else {
            REG_BG2PA_SUB = 256; REG_BG2PB_SUB = 0; REG_BG2PC_SUB = 0; REG_BG2PD_SUB = 256;
            REG_BG2X_SUB = x; REG_BG2Y_SUB = (y - 192) * 256;
            SUB_WIN0_X0 = 0; SUB_WIN0_X1 = 128; SUB_WIN1_X0 = 128; SUB_WIN1_X1 = 0;
            SUB_WIN0_Y0 = SUB_WIN1_Y0 = 0; SUB_WIN0_Y1 = SUB_WIN1_Y1 = 192 - y;
            SUB_WIN_IN = above << 8 | above; SUB_WIN_OUT = below;
        }
    }
    if (s == BOTTOM) { REG_BG3X = x; REG_BG3Y = y * 256; }
    else { REG_BG3X_SUB = x; REG_BG3Y_SUB = y * 256; }
    if (split == canvas_split[s]) return;
    canvas_split[s] = split;
    u32 more = DISPLAY_BG2_ACTIVE | DISPLAY_WIN0_ON | DISPLAY_WIN1_ON;
    if (s == TOP) REG_DISPCNT_SUB = split ? (REG_DISPCNT_SUB & ~7) | 5 | more : (REG_DISPCNT_SUB & ~(7 | more)) | 3;
    else {
        if (split) REG_DISPCNT |= DISPLAY_BG2_ACTIVE; else REG_DISPCNT &= ~DISPLAY_BG2_ACTIVE;
        set_main_mode();
    }
}

void nds_canvas(u32 s, u32 on) {
    if (s > 1 || on == canvas_on[s]) return;
    if (on && s == BOTTOM) {
        if (space_on) stop("the canvas and 3D textures", "share memory: use one of them");
        nds_layer_hide(BOTTOM, 2);
        vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
        dmaFillWords(0, canvas[s], 256 * 256 * 2);
        REG_BG3CNT = BG_BMP16_256x256 | BG_BMP_BASE(8) | BG_WRAP_ON | BG_PRIORITY(3);
        REG_BG3PA = 256; REG_BG3PB = 0; REG_BG3PC = 0; REG_BG3PD = 256;
        REG_BG3X = 0; REG_BG3Y = 0;
    } else if (on) {
        if ((REG_DISPCNT_SUB & 7) == 5) stop("the canvas and nds.Surface", "share memory: use one of them");
        for (int i = 0; i < LAYERS; i++) nds_layer_hide(TOP, i);
        tiles_used[TOP] = 1; // the canvas writes over them
        palettes_used[TOP] = 0;
        move_top_font(true);
        dmaFillWords(0, canvas[s], 256 * 192 * 2);
        REG_BG3CNT_SUB = BG_BMP16_256x256 | BG_BMP_BASE(2) | BG_WRAP_ON | BG_PRIORITY(3);
        REG_BG3PA_SUB = 256; REG_BG3PB_SUB = 0; REG_BG3PC_SUB = 0; REG_BG3PD_SUB = 256;
        REG_BG3X_SUB = 0; REG_BG3Y_SUB = 0;
        REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~7) | 3;
    } else {
        *display(s) &= ~DISPLAY_BG3_ACTIVE;
        free(sheet[s]);
        sheet[s] = NULL;
        memset(changed[s], 0, sizeof(changed[s]));
        memset(parts[s], 0, sizeof(parts[s]));
        nds_canvas_scroll(s, 0, 0);
        move_canvas(s);
        if (s == TOP) {
            REG_DISPCNT_SUB &= ~7;
            move_top_font(false);
        }
    }
    if (on) *display(s) |= DISPLAY_BG3_ACTIVE;
    canvas_on[s] = on;
    if (s == BOTTOM) set_main_mode();
}

// The copy in memory, to change these rows of it, from one column to another.
u16 *canvas_part(int s, s32 x, s32 right, s32 y, s32 end) {
    if (!sheet[s]) { // nds.Surface opens the canvas too and never needs it
        sheet[s] = memalign(32, 256 * 192 * 2);
        if (!sheet[s]) stop("out of memory", "opening the canvas");
        memset(sheet[s], 0, 256 * 192 * 2);
    }
    if (x < 0) x = 0;
    if (right > 256) right = 256;
    if (x >= right) return sheet[s];
    u32 part = (2 << (right - 1) / 16) - (1 << x / 16);
    for (; y < end; y++) {
        changed[s][y / 32] |= BIT(y % 32);
        parts[s][y] |= part;
    }
    return sheet[s];
}
u16 *canvas_rows(int s, s32 y, s32 end) { return canvas_part(s, 0, 256, y, end); }

// Blocks of 32 bytes. Read through the cache, so nothing has to leave it first.
ITCM_CODE static void copy_blocks(u32 *to, const u32 *from, u32 count) {
    asm volatile("1: ldmia %1!, {r3-r6, r8-r10, r12}\n"
                 "   subs %2, %2, #1\n"
                 "   stmia %0!, {r3-r6, r8-r10, r12}\n"
                 "   bne 1b"
                 : "+r"(to), "+r"(from), "+r"(count) : : "r3", "r4", "r5", "r6", "r8", "r9", "r10", "r12", "cc", "memory");
}
void canvas_frame(void) {
    // After a frame that took too long, the wait for the vertical blank is over at once, as that one was missed.
    // A canvas that moves in the middle of the screen would show half of each place, so it waits for the next.
    if (scrolls[TOP] || scrolls[BOTTOM])
        for (int i = 0; i < 2 && (REG_VCOUNT < 192 || REG_VCOUNT > 250); i++) cothread_yield_irq(IRQ_VBLANK);
    // Both move before any pixels go out: a whole canvas takes 29 to 46 lines, and the other would move after them.
    for (int s = 0; s < 2; s++) move_canvas(s);
    for (int s = 0; s < 2; s++) { // the bottom one first: it changes more
        if (!sheet[s]) continue;
        for (u32 y = 0; y < 192;) {
            if (!changed[s][y / 32]) { y = (y | 31) + 1; continue; }
            if (!(changed[s][y / 32] & BIT(y % 32))) { y++; continue; }
            u32 from = y;
            while (y < 192 && parts[s][y] == 0xFFFF) y++;
            if (y == from) {
                for (u32 left = parts[s][y], x = 0; left; ) {
                    u32 skip = __builtin_ctz(left), wide = __builtin_ctz(~(left >> skip));
                    x += skip;
                    copy_blocks((u32 *)(canvas[s] + y * 256 + x * 16), (u32 *)(sheet[s] + y * 256 + x * 16), wide);
                    x += wide;
                    left >>= skip + wide;
                }
                y++;
                continue;
            }
            DC_FlushRange(sheet[s] + from * 256, (y - from) * 512);
            dmaCopyWords(3, sheet[s] + from * 256, canvas[s] + from * 256, (y - from) * 512);
        }
        memset(changed[s], 0, sizeof(changed[s]));
        memset(parts[s], 0, sizeof(parts[s]));
    }
}

void nds_canvas_box(u32 s, s32 x, s32 y, s32 w, s32 h, u32 rgb15) {
    if (s > 1 || !canvas_on[s] || w <= 0 || h <= 0 || x >= 256 || y >= 192) return;
    s32 right = w > 256 - x ? 256 : x + w, down = h > 192 - y ? 192 : y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= right || y >= down) return;
    u32 color = rgb15 | BIT(15), two = color | color << 16;
    for (u16 *row = canvas_part(s, x, right, y, down) + y * 256; y < down; y++, row += 256) {
        u16 *to = row + x, *end = row + right;
        if ((u32)to & 2) *to++ = color;
        for (; to + 16 <= end; to += 16) {
            u32 *w = (u32 *)to;
            w[0] = two; w[1] = two; w[2] = two; w[3] = two; w[4] = two; w[5] = two; w[6] = two; w[7] = two;
        }
        while (to < end) *to++ = color;
    }
}

void nds_canvas_line(u32 s, s32 x, s32 y, s32 x1, s32 y1, u32 rgb15) {
    s32 dx = abs(x1 - x), dy = -abs(y1 - y), sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1, e = dx + dy;
    if (s > 1 || !canvas_on[s] || dx > 4096 || -dy > 4096) return;
    s32 top = y < y1 ? y : y1, end = (y < y1 ? y1 : y) + 1;
    if (end <= 0 || top >= 192) return;
    u16 *to = canvas_part(s, x < x1 ? x : x1, (x < x1 ? x1 : x) + 1, top < 0 ? 0 : top, end > 192 ? 192 : end), color = rgb15 | BIT(15);
    if ((u32)x < 256 && (u32)x1 < 256 && top >= 0 && end <= 192) { // all of it shows
        u16 *last = to + y1 * 256 + x1;
        s32 down = sy * 256;
        for (to += y * 256 + x;;) {
            *to = color;
            if (to == last) return;
            s32 twice = 2 * e;
            if (twice >= dy) { e += dy; to += sx; }
            if (twice <= dx) { e += dx; to += down; }
        }
    }
    while (1) {
        if ((u32)x < 256 && (u32)y < 192) to[y * 256 + x] = color;
        if (x == x1 && y == y1) break;
        s32 twice = 2 * e;
        if (twice >= dy) { e += dy; x += sx; }
        if (twice <= dx) { e += dx; y += sy; }
    }
}

void nds_canvas_pixels(u32 s, s32 x, s32 y, s32 w, const u16 *pixels, u32 count) {
    if (s > 1 || !canvas_on[s] || w <= 0 || x >= 256 || y >= 192) return;
    for (; count && y < 192; y++) {
        s32 n = count < (u32)w ? (s32)count : w, from = x < 0 ? -x : 0, end = n > 256 - x ? 256 - x : n;
        if (y >= 0 && from < end) {
            u16 *to = canvas_part(s, x + from, x + end, y, y + 1) + y * 256 + x;
            for (s32 i = from; i < end; i++) to[i] = pixels[i] | BIT(15);
        }
        pixels += n;
        count -= n;
    }
}

// Rows of 16-bit pixels where those without bit 15 are holes, into the canvas or another list. This
// is what a game does hundreds of times a frame, so it runs from the fast memory.
ITCM_CODE void nds_paste(const u16 *from, u32 count, s32 wide, s32 cx, s32 cy, s32 w, s32 h, u16 *to, u32 to_count, s32 to_wide, s32 x, s32 y) {
    Paste p;
    if (paste_clip(&p, from, count, wide, cx, cy, w, h, to, to_count, to_wide, x, y)) paste_rows(&p);
}
void nds_canvas_paste(u32 s, const u16 *from, u32 count, s32 wide, s32 cx, s32 cy, s32 w, s32 h, s32 x, s32 y) {
    if (s > 1 || !canvas_on[s] || h <= 0 || y >= 192 || (s64)y + h <= 0) return;
    s32 end = h > 192 - y ? 192 : y + h;
    if (w <= 0 || x >= 256 || (s64)x + w <= 0) return;
    nds_paste(from, count, wide, cx, cy, w, h, canvas_part(s, x, w > 256 - x ? 256 : x + w, y < 0 ? 0 : y, end), 256 * 192, 256, x, y);
}

#ifdef NDS_PLAY
// Where the top screen's layers were put last: these registers can only be written.
static SubPlace place_now;
static void keep_place(void) {
    SubPlace *p = &place_now;
    const Layer *l = &layers[TOP][2];
    bool canvas_or_surface = canvas_on[TOP] || !l->flat;
    s32 straight[6] = {256, 0, 0, 256, canvas_on[TOP] ? scroll_x[TOP] * 256 : 0, canvas_on[TOP] ? scroll_y[TOP] * 256 : 0};
    if (canvas_or_surface) memcpy(p->affine[1], straight, sizeof(straight));
    else {
        s32 angle = degreesToAngle(l->angle), c = cosLerp(angle) * 16 / l->scale, d = sinLerp(angle) * 16 / l->scale;
        s32 turned[6] = {c, d, -d, c, (wrap(l->x, l->bg->w * 8) + 128) * 256 - c * 128 - d * 96, (wrap(l->y, l->bg->h * 8) + 96) * 256 + d * 128 - c * 96};
        memcpy(p->affine[1], turned, sizeof(turned));
    }
    straight[5] -= 192 * 256; // the canvas's second layer
    memcpy(p->affine[0], straight, sizeof(straight));
    s32 y = 192 - scroll_y[TOP];
    p->window[0] = 128; p->window[1] = 128 << 8; p->window[2] = p->window[3] = y; // as move_canvas has them
    for (int row = 0; row < 192; row++) {
        if (showing[TOP]) { memcpy(p->row[row], showing[TOP][row].layer, sizeof(p->row[row])); continue; }
        memset(p->row[row], 0, sizeof(p->row[row]));
        for (int i = 0; i < LAYERS; i++) if (layers[TOP][i].bg) p->row[row][i + 1] = (bg_scroll){layers[TOP][i].x & 511, layers[TOP][i].y & 255};
    }
    p->backdrops = backdrop_rows[TOP];
    memcpy(p->backdrop, backdrops[TOP], sizeof(p->backdrop));
}
void video_place(SubPlace *out) { *out = place_now; }
#endif

void video_frame(void) {
    oamUpdate(&oamMain);
    oamUpdate(&oamSub);
    for (int s = 0; s < 2; s++) palette_frame(s);
    canvas_frame(); // early, before the screen gets to the first row
    turn++;
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < SPRITES; i++) if (shown[s][i] >= 0) used_at[s][shown[s][i]] = turn;
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < LAYERS; i++) layer_frame(s, i);
    rows_frame(TOP);
    rows_frame(BOTTOM);
#ifdef NDS_PLAY
    keep_place();
#endif
}
