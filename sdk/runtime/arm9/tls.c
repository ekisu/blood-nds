// Mbed TLS platform hooks, std.sys.Random and std.sys.TlsRoots for games with https = true.
#include <dswifi9.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <mbedtls/entropy.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha512.h>
#include <psa/crypto.h>

#include "net.h"
#include "roots.h"

#if defined(MBEDTLS_SSL_PROTO_TLS1_2) || !defined(MBEDTLS_SSL_PROTO_TLS1_3)
#error "Rebuild the ARM9 library and headers for TLS 1.3 only"
#endif

// ---- clock ----

mbedtls_ms_time_t mbedtls_ms_time(void) { return systemCounterGetTicks() * 64000 / BUS_CLOCK; }
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *t, struct tm *out) { return gmtime_r(t, out); }

// ---- random numbers ----

// The DS has no random number generator, and DSWifi's holds only 32 bits, which can be guessed by
// trying them all. So hash together everything a stranger cannot know: noise from the microphone,
// when things happened, and a seed on the card that every run replaces. Only the noise counts: times
// can be guessed, and a card can be copied, restored, read-only or first used by a run without noise.
// Without noise there are no random numbers, and so no TLS.
#define SEED_FILE "/_nds/blood-nds.seed"
#define NOISE 4096 // samples: a quarter of a second at 16 kHz
#define SURPRISES (NOISE / 8)
#define FARTHEST 1024 // samples

uint32_t Wifi_Random(void);
static u8 secret[64];
static s16 noise_buffer[512] __attribute__((aligned(32)));
static s16 *volatile noise;
static vu32 noise_len;

static void noise_heard(void *data, int bytes) {
    const s16 *in = memUncached(data);
    for (int i = 0; noise && i < bytes / 2 && noise_len < NOISE; i++) noise[noise_len++] = in[i];
}

static void stir(mbedtls_sha512_context *h, const void *data, size_t len) { mbedtls_sha512_update(h, data, len); }
static void stir_moment(mbedtls_sha512_context *h) {
    u64 now = systemCounterGetTicks();
    // std.sys.Random is available before Wi-Fi allocates its shared state.
    u32 more[2] = {Wifi_CheckInit() ? Wifi_Random() : 0, REG_VCOUNT};
    stir(h, &now, sizeof(now));
    stir(h, more, sizeof(more));
}

// Whether noise has all its samples and they are hard to guess. An absent, silent or stuck microphone and a
// short loop repeat what came some samples before, or change by as much as it did. Being wrong about one
// sample in eight is worth some 800 bits at most (0.19 each), and a key needs 256. This finds simple
// faults; it does not prove that the rest is noise.
static bool noisy(void) {
    if (noise_len < NOISE) return false;
    const s16 *s = noise;
    for (u32 back = 1; back <= FARTHEST; back++) {
        u32 values = 0, steps = 0;
        for (u32 i = back + 1; i < NOISE && (values < SURPRISES || steps < SURPRISES); i++) {
            values += s[i] != s[i - back];
            steps += (u16)(s[i] - s[i - 1]) != (u16)(s[i - back] - s[i - back - 1]);
        }
        if (values < SURPRISES || steps < SURPRISES) return false;
    }
    return true;
}

// Fill noise, from the game's recording if there is one. A microphone that gives nothing for a second is not there.
static void hear(mbedtls_sha512_context *h) {
    bool shared = mic_on;
    u32 from = mic_written;
    if (!shared) {
#ifdef NDS_ARM7
        // Never steal timer 1 from the ARM7 loop. Without noise, the
        // existing entropy check rejects this request and can retry later.
        if (!nds7_claim_mic()) return;
#endif
        DC_FlushRange(noise_buffer, sizeof(noise_buffer));
        if (!soundMicRecord(noise_buffer, sizeof(noise_buffer), MicFormat_12Bit, 16000, noise_heard)) {
#ifdef NDS_ARM7
            nds7_release_mic();
#endif
            return;
        }
    }
    for (u32 idle = 0, before = 0; idle < 60 && noise_len < NOISE; idle++) {
        cothread_yield_irq(IRQ_VBLANK);
        if (shared) noise_len += mic_peek(noise + noise_len, from + noise_len, NOISE - noise_len);
        if (noise_len != before) idle = 0;
        before = noise_len;
        stir_moment(h);
        alive();
    }
    if (shared) return;
    soundMicOff();
    for (int i = 0; i < 2; i++) cothread_yield_irq(IRQ_VBLANK); // a last block may be on its way
#ifdef NDS_ARM7
    nds7_release_mic();
#endif
}

static bool gather(void) {
    noise_len = 0;
    if (!(noise = malloc(NOISE * sizeof(s16)))) return false;
    mbedtls_sha512_context h;
    mbedtls_sha512_init(&h);
    mbedtls_sha512_starts(&h, 0);
    stir(&h, secret, sizeof(secret));

    hear(&h);
    bool good = noisy();
    stir(&h, noise, noise_len * sizeof(s16));
    mbedtls_platform_zeroize(noise, NOISE * sizeof(s16));
    s16 *old = noise;
    noise = NULL;
    free(old);
    time_t now = time(NULL);
    stir(&h, &now, sizeof(now));
    stir(&h, PersonalData, sizeof(*PersonalData));

    bool card = card_ready();
    FILE *f = card ? fopen(SEED_FILE, "rb") : NULL;
    if (f) {
        u8 seed[64];
        size_t n = fread(seed, 1, sizeof(seed), f);
        fclose(f);
        stir(&h, seed, n);
        mbedtls_platform_zeroize(seed, sizeof(seed));
    }
    stir_moment(&h);
    mbedtls_sha512_finish(&h, secret);
    mbedtls_sha512_free(&h);
    if (card) {
        // The seed for next time is a hash of the secret, so reading it does not reveal this run's.
        u8 next[sizeof(secret) + 1], seed[64];
        memcpy(next, secret, sizeof(secret));
        next[sizeof(secret)] = 'n';
        mbedtls_sha512(next, sizeof(next), seed, 0);
        mkdir("/_nds", 0777);
        if ((f = fopen(SEED_FILE, "wb"))) { fwrite(seed, 1, sizeof(seed), f); fclose(f); }
        mbedtls_platform_zeroize(next, sizeof(next));
        mbedtls_platform_zeroize(seed, sizeof(seed));
    }
    return good;
}

int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *got) {
    (void)data;
    static bool gathered;
    static u32 turn;
    *got = 0;
    // The next call listens again.
    if (!gathered && !(gathered = gather())) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    while (*got < len) {
        mbedtls_sha512_context h;
        u8 block[64];
        mbedtls_sha512_init(&h);
        mbedtls_sha512_starts(&h, 0);
        stir(&h, secret, sizeof(secret));
        turn++;
        stir(&h, &turn, sizeof(turn));
        stir_moment(&h);
        mbedtls_sha512_finish(&h, block);
        mbedtls_sha512_free(&h);
        // One half goes out and the other changes the secret, so neither reveals earlier output.
        size_t n = len - *got < 32 ? len - *got : 32;
        memcpy(out + *got, block, n);
        for (int i = 0; i < 32; i++) secret[i] ^= block[32 + i];
        mbedtls_platform_zeroize(block, sizeof(block));
        *got += n;
    }
    return 0;
}

// ---- trusted roots ----

// The ROM link supplies both bounds of the store packed by nix/roots.pl.
extern const u8 nds_roots[], nds_roots_end[];
int32_t nds_root_der(u32 index, u8 *out, u32 room) {
    return root_der(nds_roots, (uintptr_t)nds_roots_end - (uintptr_t)nds_roots, index, out, room);
}

// Keep PSA initialization and microphone sampling off the game's stack.
// Only the game thread calls nds_random_bytes; transfer workers never use it.
#ifndef NDS_EMU
#define DEEP_KB 32
static u32 deep[DEEP_KB * 256] __attribute__((aligned(32)));
__attribute__((naked, noipa)) static int run_on(void *top, int (*work)(void *), void *with) {
    __asm__("push {r4, lr}\n mov r4, sp\n mov sp, r0\n mov r0, r2\n blx r1\n mov sp, r4\n pop {r4, pc}\n");
}

typedef struct { u8 *data; u32 len; } RandomRequest;
static int random_now(void *with) {
    RandomRequest *r = with;
    return psa_crypto_init() == PSA_SUCCESS && psa_generate_random(r->data, r->len) == PSA_SUCCESS;
}

static bool random_on_stack(u8 *out, u32 room) {
    if (!deep[0]) for (u32 i = 0; i < DEEP_KB * 256; i++) deep[i] = UNTOUCHED;
    int ok = run_on(deep + DEEP_KB * 256, random_now, &(RandomRequest){out, room});
    for (int i = 0; i < 8; i++) if (deep[i] != UNTOUCHED) stop("stack overflow", "in the random generator");
    return ok;
}
#endif

u32 nds_random_bytes(u8 *out, u32 room) {
    // The emulator's microphone and saved state are reproducible.
#ifndef NDS_EMU
    if (room && room <= 256 && random_on_stack(out, room)) return room;
#endif
    if (room) mbedtls_platform_zeroize(out, room);
    return 0;
}
