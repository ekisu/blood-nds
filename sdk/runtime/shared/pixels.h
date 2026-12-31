// Putting a part of one list of 16-bit pixels in another. The console draws with it, and so does
// sdk/nds/emulated.c for lists that stay on the computer.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct { const uint16_t *from; uint16_t *to; int32_t wide, to_wide, w, h, x, y; } Paste;

// What is left of a cut inside both lists. False when that is nothing. Any number may come in.
static inline bool paste_clip(Paste *p, const uint16_t *from, uint32_t count, int32_t wide, int32_t cx, int32_t cy, int32_t w, int32_t h,
                              uint16_t *to, uint32_t to_count, int32_t to_wide, int32_t x, int32_t y) {
    if (wide <= 0 || to_wide <= 0) return false;
    int64_t left = 0, top = 0, right = w, end = h;
    if (left < -(int64_t)cx) left = -(int64_t)cx;
    if (left < -(int64_t)x) left = -(int64_t)x;
    if (right > (int64_t)wide - cx) right = (int64_t)wide - cx;
    if (right > (int64_t)to_wide - x) right = (int64_t)to_wide - x;
    if (top < -(int64_t)cy) top = -(int64_t)cy;
    if (top < -(int64_t)y) top = -(int64_t)y;
    // Dividing is slow here, so only when the last row is past the end of a list.
    if ((cy + end) * wide > count) end = (int64_t)(count / wide) - cy;
    if ((y + end) * to_wide > to_count) end = (int64_t)(to_count / to_wide) - y;
    if (left >= right || top >= end) return false;
    p->from = from + (uint32_t)(cy + top) * wide + (uint32_t)(cx + left);
    p->to = to + (uint32_t)(y + top) * to_wide + (uint32_t)(x + left);
    p->wide = wide;
    p->to_wide = to_wide;
    p->w = right - left;
    p->h = end - top;
    p->x = x + left;
    p->y = y + top;
    return true;
}

typedef uint32_t __attribute__((may_alias)) Two; // pixels
#define SOLID 0x80008000

static inline void paste_two(uint16_t *to, uint32_t two) {
    if ((two & SOLID) == SOLID) *(Two *)to = two;
    else if (two & 0x8000) to[0] = two;
    else if (two & 0x80000000) to[1] = two >> 16;
}
// Pixels with bit 15. When both lists are at the same half of a word, it goes two pixels at a time, and
// on the console eight, because memory gives four words in a row much faster than one by one.
static inline void paste_rows(const Paste *p) {
    const uint16_t *from = p->from;
    uint16_t *to = p->to;
    for (int32_t rows = p->h; rows; rows--, from += p->wide - p->w, to += p->to_wide - p->w) {
        const uint16_t *end = from + p->w;
        if (!(((uintptr_t)from ^ (uintptr_t)to) & 2)) {
            if ((uintptr_t)from & 2) { uint32_t c = *from++; if (c & 0x8000) *to = c; to++; }
#ifdef __arm__
            for (; end - from >= 8; to += 8) {
                register uint32_t a asm("r4"), b asm("r5"), c asm("r6"), d asm("r7");
                asm("ldmia %0!, {r4-r7}" : "+r"(from), "=r"(a), "=r"(b), "=r"(c), "=r"(d) : : "memory");
                if ((a & b & c & d & SOLID) == SOLID) asm("stmia %0, {r4-r7}" : : "r"(to), "r"(a), "r"(b), "r"(c), "r"(d) : "memory");
                else if ((a | b | c | d) & SOLID) {
                    paste_two(to, a);
                    paste_two(to + 2, b);
                    paste_two(to + 4, c);
                    paste_two(to + 6, d);
                }
            }
#endif
            for (; end - from >= 2; from += 2, to += 2) paste_two(to, *(const Two *)from);
        }
        while (from < end) { uint32_t c = *from++; if (c & 0x8000) *to = c; to++; }
    }
}
