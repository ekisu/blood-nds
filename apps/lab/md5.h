// MD5, to tell whether two pieces of a file are the same. It is the sum that both the console and Perl do fast.
#pragma once
#include <nds.h>
#include <string.h>

typedef struct { u32 sum[4]; u32 bytes; u8 rest[64]; } Md5; // up to 4 GB

#define F1(x, y, z) ((z) ^ ((x) & ((y) ^ (z))))
#define F2(x, y, z) F1(z, x, y)
#define F3(x, y, z) ((x) ^ (y) ^ (z))
#define F4(x, y, z) ((y) ^ ((x) | ~(z)))
#define STEP(f, a, b, c, d, n, k, s) a += f(b, c, d) + w[n] + k##u; a = (a << s | a >> (32 - s)) + b
#define FOUR(f, n0, n1, n2, n3, k0, k1, k2, k3, s0, s1, s2, s3) \
    STEP(f, a, b, c, d, n0, k0, s0); STEP(f, d, a, b, c, n1, k1, s1); STEP(f, c, d, a, b, n2, k2, s2); STEP(f, b, c, d, a, n3, k3, s3)
// data is at a multiple of 4.
__attribute__((noinline)) ITCM_CODE static void md5_blocks(u32 *sum, const u32 *w, u32 count) {
    u32 a = sum[0], b = sum[1], c = sum[2], d = sum[3];
    for (; count; count--, w += 16) {
        u32 a0 = a, b0 = b, c0 = c, d0 = d;
        FOUR(F1, 0, 1, 2, 3, 0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 7, 12, 17, 22);
        FOUR(F1, 4, 5, 6, 7, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 7, 12, 17, 22);
        FOUR(F1, 8, 9, 10, 11, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 7, 12, 17, 22);
        FOUR(F1, 12, 13, 14, 15, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 7, 12, 17, 22);
        FOUR(F2, 1, 6, 11, 0, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 5, 9, 14, 20);
        FOUR(F2, 5, 10, 15, 4, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 5, 9, 14, 20);
        FOUR(F2, 9, 14, 3, 8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 5, 9, 14, 20);
        FOUR(F2, 13, 2, 7, 12, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 5, 9, 14, 20);
        FOUR(F3, 5, 8, 11, 14, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 4, 11, 16, 23);
        FOUR(F3, 1, 4, 7, 10, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 4, 11, 16, 23);
        FOUR(F3, 13, 0, 3, 6, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 4, 11, 16, 23);
        FOUR(F3, 9, 12, 15, 2, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 4, 11, 16, 23);
        FOUR(F4, 0, 7, 14, 5, 0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 6, 10, 15, 21);
        FOUR(F4, 12, 3, 10, 1, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 6, 10, 15, 21);
        FOUR(F4, 8, 15, 6, 13, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 6, 10, 15, 21);
        FOUR(F4, 4, 11, 2, 9, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391, 6, 10, 15, 21);
        a += a0; b += b0; c += c0; d += d0;
    }
    sum[0] = a; sum[1] = b; sum[2] = c; sum[3] = d;
}
#undef STEP
#undef FOUR
#undef F1
#undef F2
#undef F3
#undef F4

static void md5_start(Md5 *m) { *m = (Md5){.sum = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476}}; }
static void md5_add(Md5 *m, const u8 *data, u32 len) {
    u32 have = m->bytes & 63;
    m->bytes += len;
    if (have || ((u32)data & 3)) {
        // Through the 64 bytes here: the rest of a block, or data at an odd place
        while (len) {
            u32 n = 64 - have < len ? 64 - have : len;
            memcpy(m->rest + have, data, n);
            data += n; len -= n; have += n;
            if (have < 64) return;
            md5_blocks(m->sum, (const u32 *)(void *)m->rest, 1);
            have = 0;
            if (!((u32)data & 3)) break;
        }
    }
    md5_blocks(m->sum, (const u32 *)(const void *)data, len / 64);
    memcpy(m->rest, data + (len & ~63), len & 63);
}
static void md5_end(Md5 *m, u8 *out) {
    u32 bits[2] = {m->bytes << 3, m->bytes >> 29}, have = m->bytes & 63;
    static const u8 pad[64] = {0x80};
    md5_add(m, pad, have < 56 ? 56 - have : 120 - have);
    md5_add(m, (const u8 *)bits, 8);
    memcpy(out, m->sum, 16);
}
