// nds.Surface: boxes and text over the bottom screen, or over both as one of 256x384. A frame is a
// list of shapes; only the part that differs from the last list is drawn, in memory, and copied to
// the screens during the vertical blank, so nothing half drawn ever shows.
#include <stdlib.h>
#include <string.h>

#include "runtime.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define W 256
#define H 384
static s32 height = H; // 192 when only the bottom screen is ours
#define SHAPES 512
#define WORDS 8192

typedef struct { s16 x0, y0, x1, y1; } Box;
typedef struct { Box at, clip; u16 color; u8 alpha, radius; u16 text, len; u8 font; } Shape; // len: a run of text; font 0: the console's
typedef struct { Shape shapes[SHAPES]; char words[WORDS]; u32 count, used; } List;

static List *now, *old;
static u16 *back;
#define PARTS 12
static Box dirty[PARTS]; // waiting to be copied; none crosses from one screen to the other
static u32 dirty_count;
static Box bounds; // where shapes added now may draw
static const u8 *font; // the console's, 8x8
static u32 font_bpp, font_first, font_count;

static bool empty(Box b) { return b.x0 >= b.x1 || b.y0 >= b.y1; }
static Box cut(Box a, Box b) {
    return (Box){MAX(a.x0, b.x0), MAX(a.y0, b.y0), MIN(a.x1, b.x1), MIN(a.y1, b.y1)};
}
static Box join(Box a, Box b) {
    if (empty(a)) return b;
    if (empty(b)) return a;
    return (Box){MIN(a.x0, b.x0), MIN(a.y0, b.y0), MAX(a.x1, b.x1), MAX(a.y1, b.y1)};
}

// First thing in the vertical blank: the beam is off the screen while this copies.
static void flush(void) {
    for (u32 i = 0; i < dirty_count; i++) {
        Box b = dirty[i];
        int s = b.y0 >= 192;
        u16 *to = s == 0 ? BG_GFX_SUB : (u16 *)0x06020000;
        u32 x0 = b.x0 & ~1, bytes = ((b.x1 + 1) & ~1) - x0;
        bytes *= 2;
        for (s32 y = b.y0; y < b.y1; y++) memcpy(to + (y - s * 192) * W + x0, back + y * W + x0, bytes);
    }
    dirty_count = 0;
}

static s32 area(Box b) { return (b.x1 - b.x0) * (b.y1 - b.y0); }

// Adds a changed box to a list, joined with those it touches or nearly touches. Each screen has
// half of the list; when that is full, the box joins the one it makes grow the least.
static void change(Box *list, u32 *count, Box b) {
    if (empty(b)) return;
    while (1) {
        s32 best = -1, least = 0, here = 0;
        for (u32 i = 0; i < *count; i++) {
            if ((list[i].y0 >= 192) != (b.y0 >= 192)) continue;
            here++;
            s32 grows = area(join(b, list[i])) - area(b) - area(list[i]);
            if (!empty(cut(list[i], b))) grows = -1; // never draw a pixel twice
            if (best < 0 || grows < least) { best = i; least = grows; }
        }
        if (best < 0 || (least > 400 && here < PARTS / 2)) break;
        b = join(b, list[best]);
        list[best] = list[--*count];
    }
    list[(*count)++] = b;
}

// Main memory is slow to write one pixel at a time and quick in bursts.
static void span(u16 *p, s32 n, u16 color) {
    typedef struct { u32 w[8]; } __attribute__((may_alias)) Burst;
    if (n > 0 && (u32)p & 2) { *p++ = color; n--; }
    if (n >= 16) {
        u32 c = color | (u32)color << 16;
        Burst b = {{c, c, c, c, c, c, c, c}};
        for (; n >= 16; n -= 16, p += 16) *(Burst *)p = b;
    }
    while (n-- > 0) *p++ = color;
}

void nds_ui_open(u32 low) {
    if (back) return;
    if (low) {
        height = 192;
        lcdMainOnTop();
    }
    bounds = (Box){0, 0, W, height};
    back = calloc(W * height, 2);
    now = calloc(1, sizeof(List));
    old = calloc(1, sizeof(List));
    if (!back || !now || !old) stop("out of memory", "opening nds.Surface");
    ui_console_font(&font, &font_bpp, &font_first, &font_count);
    nds_canvas(TOP, 0);
    if (!low) nds_canvas(BOTTOM, 1);
    dmaFillWords(0, BG_GFX_SUB, 128 * 1024);
    REG_DISPCNT_SUB = MODE_5_2D | DISPLAY_BG3_ACTIVE;
    REG_BG3CNT_SUB = BG_BMP16_256x256 | BG_BMP_BASE(0) | BG_PRIORITY(3);
    REG_BG3PA_SUB = 256; REG_BG3PB_SUB = 0; REG_BG3PC_SUB = 0; REG_BG3PD_SUB = 256;
    REG_BG3X_SUB = 0; REG_BG3Y_SUB = 0;
    ui_frame = flush;
}

// Give the memory back, 139 KB or 235 KB, and leave the screens black: for a program that goes on to draw
// them by itself. nds_ui_open starts again from nothing.
void nds_ui_close(void) {
    if (!back) return;
    ui_frame = NULL;
    dirty_count = 0;
    REG_DISPCNT_SUB &= ~DISPLAY_BG3_ACTIVE;
    if (height == H) nds_canvas(BOTTOM, 0);
    free(back); free(now); free(old);
    back = NULL; now = old = NULL;
    height = H;
}

static s32 near(s64 v) { return v < -4096 ? -4096 : v > 4096 ? 4096 : v; } // a Box holds 16 bits
void nds_ui_clip(s32 x, s32 y, s32 w, s32 h) {
    bounds = cut((Box){0, 0, W, height}, (Box){near(x), near(y), near((s64)x + w), near((s64)y + h)});
}

static Shape *add(s32 x, s32 y, s32 w, s32 h, u32 rgb15, u32 alpha) {
    if (!back || now->count == SHAPES || alpha == 0) return NULL;
    Box at = {near(x), near(y), near((s64)x + w), near((s64)y + h)};
    if (empty(cut(at, bounds))) return NULL;
    Shape *s = &now->shapes[now->count++];
    memset(s, 0, sizeof(*s));
    s->at = at; s->clip = bounds; s->color = rgb15; s->alpha = alpha > 32 ? 32 : alpha;
    return s;
}
void nds_ui_box(s32 x, s32 y, s32 w, s32 h, s32 radius, u32 rgb15, u32 alpha) {
    Shape *s = add(x, y, w, h, rgb15, alpha);
    s32 most = MIN(w, h) / 2;
    if (s) s->radius = MAX(0, MIN(radius, MIN(most, 255)));
}
void nds_ui_text(s32 x, s32 y, u32 rgb15, u32 alpha, const char *text, u32 len) {
    if (!back || now->used + len > WORDS || !len) return;
    Shape *s = add(x, y, len * 8, 8, rgb15, alpha);
    if (!s) return;
    memcpy(now->words + now->used, text, len);
    s->text = now->used; s->len = len;
    now->used += len;
}

void nds_ui_words(u32 id, s32 x, s32 y, u32 rgb15, u32 alpha, const char *text, u32 len) {
    if (!back || id >= nds_font_count || now->used + len > WORDS || !len) return;
    s32 w = 0;
    s32 end = 0;
    for (u32 i = 0; i < len; i++) {
        if (text[i] < 32 || text[i] > 126) continue;
        end = MAX(end, w + nds_fonts[id].cell[text[i] - 32]);
        w += nds_fonts[id].wide[text[i] - 32];
    }
    w = MAX(w, end);
    Shape *s = add(x, y, w, nds_fonts[id].tall, rgb15, alpha);
    if (!s) return;
    memcpy(now->words + now->used, text, len);
    s->text = now->used; s->len = len; s->font = id + 1;
    now->used += len;
}

static bool same(const Shape *a, const Shape *b) {
    return !memcmp(&a->at, &b->at, sizeof(Box)) && !memcmp(&a->clip, &b->clip, sizeof(Box)) && a->color == b->color &&
           a->alpha == b->alpha && a->radius == b->radius && a->len == b->len && a->font == b->font &&
           !memcmp(now->words + a->text, old->words + b->text, a->len);
}

static inline u16 mix(u16 under, u16 over, u32 alpha) {
    u32 a = (under | (u32)under << 16) & 0x03E07C1F, b = (over | (u32)over << 16) & 0x03E07C1F;
    a = (a + (((b - a) * alpha) >> 5)) & 0x03E07C1F;
    return BIT(15) | a | a >> 16;
}

// A run of text in one of the game's fonts.
static void draw_words(const Shape *s, Box b, u16 color) {
    const NdsFont *f = &nds_fonts[s->font - 1];
    s32 pen = s->at.x0;
    for (u32 i = 0; i < s->len && pen < b.x1; i++) {
        u32 c = (u8)now->words[s->text + i] - 32;
        if (c > 94) continue;
        s32 wide = f->cell[c], stride = (wide + 3) / 4;
        const u8 *glyph = f->pixels + f->at[c];
        s32 x0 = MAX(b.x0 - pen, 0), x1 = MIN(b.x1 - pen, wide);
        for (s32 y = b.y0; y < b.y1 && x0 < x1; y++) {
            const u8 *row = glyph + (y - s->at.y0) * stride;
            u16 *p = back + y * W + pen;
            for (s32 x = x0; x < x1; x++) {
                if (!row[x >> 2]) { x |= 3; continue; }
                u32 ink = row[x >> 2] >> (x & 3) * 2 & 3;
                if (ink) p[x] = ink == 3 && s->alpha == 32 ? color : mix(p[x], color, s->alpha * ink / 3);
            }
        }
        pen += f->wide[c];
    }
}
static void draw(const Shape *s, Box part) {
    Box b = cut(cut(s->at, s->clip), part);
    if (empty(b)) return;
    u16 color = s->color | BIT(15);
    if (s->font) { draw_words(s, b, color); return; }
    if (s->len) {
        for (s32 y = b.y0; y < b.y1; y++)
            for (s32 x = b.x0; x < b.x1; x++) {
                u32 i = x - s->at.x0, c = (u8)now->words[s->text + i / 8] - font_first, row = y - s->at.y0;
                if (c >= font_count) continue;
                i &= 7;
                u32 ink = font_bpp == 1 ? font[c * 8 + row] >> i & 1 : font[c * 32 + row * 4 + i / 2] >> (i & 1) * 4 & 15;
                if (ink) back[y * W + x] = s->alpha == 32 ? color : mix(back[y * W + x], color, s->alpha);
            }
        return;
    }
    s32 r = s->radius, in = r;
    for (s32 y = b.y0; y < b.y1; y++) {
        s32 x0 = b.x0, x1 = b.x1, edge = MIN(y - s->at.y0, s->at.y1 - 1 - y);
        if (edge < r) {
            s32 dy = 2 * (r - edge) - 1; // in half pixels, from the middle of the row
            for (in = 0; in < r && (2 * (r - in) - 1) * (2 * (r - in) - 1) + dy * dy > 4 * r * r; in++) {}
            x0 = MAX(x0, s->at.x0 + in);
            x1 = MIN(x1, s->at.x1 - in);
        }
        u16 *p = back + y * W;
        if (s->alpha == 32) span(p + x0, x1 - x0, color);
        else for (s32 x = x0; x < x1; x++) p[x] = mix(p[x], color, s->alpha);
    }
}

// Ends a frame. Returns how many pixels changed hands, to measure with.
u32 nds_ui_show(void) {
    if (!back) return 0;
    Box part[PARTS];
    u32 parts = 0;
    static const Box screen[2] = {{0, 0, W, 192}, {0, 192, W, H}};
    // What is the same at the start and at the end needs no look, so a shape that comes or goes in the
    // middle does not make all after it look new.
    u32 n = MAX(now->count, old->count), least = MIN(now->count, old->count), start = 0, end = 0, pixels = 0;
    while (start < least && same(&now->shapes[start], &old->shapes[start])) start++;
    while (end < least - start && same(&now->shapes[now->count - 1 - end], &old->shapes[old->count - 1 - end])) end++;
    for (u32 i = start; i < n - end; i++) {
        const Shape *a = i < now->count - end ? &now->shapes[i] : NULL, *b = i < old->count - end ? &old->shapes[i] : NULL;
        if (a && b && same(a, b)) continue;
        for (int s = 0; s < 2; s++) {
            if (a) change(part, &parts, cut(cut(a->at, a->clip), screen[s]));
            if (b) change(part, &parts, cut(cut(b->at, b->clip), screen[s]));
        }
    }
    for (u32 s = 0; s < parts; s++) {
        // Start at the last shape that covers the whole part; what is under it cannot be seen.
        s32 first = now->count - 1;
        for (; first >= 0; first--) {
            const Shape *f = &now->shapes[first];
            if (f->len || f->alpha < 32) continue;
            Box in = f->at;
            in.x0 += f->radius; in.x1 -= f->radius;
            in = cut(in, f->clip);
            if (in.x0 <= part[s].x0 && in.y0 <= part[s].y0 && in.x1 >= part[s].x1 && in.y1 >= part[s].y1) break;
        }
        if (first < 0) {
            first = 0;
            for (s32 y = part[s].y0; y < part[s].y1; y++) span(back + y * W + part[s].x0, part[s].x1 - part[s].x0, BIT(15));
        }
        for (u32 i = first; i < now->count; i++) draw(&now->shapes[i], part[s]);
        change(dirty, &dirty_count, part[s]);
        pixels += (part[s].x1 - part[s].x0) * (part[s].y1 - part[s].y0);
    }
    List *t = old; old = now; now = t;
    now->count = now->used = 0;
    return pixels;
}
