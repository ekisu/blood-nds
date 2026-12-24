// TLS under nds_net_* and nds_http, in games with https = true. Mbed TLS does the protocol; this
// file supplies what a console lacks: random numbers, a clock and a place for the trusted roots.
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <poll.h> // it uses types from the ones above

#include <mbedtls/platform_time.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/psa_util.h>
#include <mbedtls/sha512.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include "net.h"

extern const u8 nds_roots[]; // see nix/roots.pl

// ---- clock ----

mbedtls_ms_time_t mbedtls_ms_time(void) { return systemCounterGetTicks() * 64000 / BUS_CLOCK; }
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *t, struct tm *out) { return gmtime_r(t, out); }

// ---- random numbers ----

// The DS has no random number generator, and DSWifi's holds only 32 bits, which can be guessed by
// trying them all. So hash together everything a stranger cannot know: noise from the microphone,
// when things happened, and a seed on the card that every run replaces.
#define SEED_FILE "/_nds/blood-nds.seed"
#define NOISE 4096 // samples: a quarter of a second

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
    u32 more[2] = {Wifi_Random(), REG_VCOUNT};
    stir(h, &now, sizeof(now));
    stir(h, more, sizeof(more));
}

static void gather(void) {
    mbedtls_sha512_context h;
    mbedtls_sha512_init(&h);
    mbedtls_sha512_starts(&h, 0);
    stir(&h, secret, sizeof(secret));

    bool noisy = false, seeded = false;
    noise = mic_on ? NULL : malloc(NOISE * sizeof(s16));
    if (noise) {
        noise_len = 0;
        DC_FlushRange(noise_buffer, sizeof(noise_buffer));
        if (soundMicRecord(noise_buffer, sizeof(noise_buffer), MicFormat_12Bit, 16000, noise_heard)) {
            for (int i = 0; i < 90 && noise_len < NOISE; i++) {
                cothread_yield_irq(IRQ_VBLANK);
                stir_moment(&h);
                alive();
            }
            soundMicOff();
            for (int i = 0; i < 2; i++) cothread_yield_irq(IRQ_VBLANK); // a last block may be on its way
            // An absent microphone repeats itself; a real one changes most of the time.
            u32 changes = 0;
            for (u32 i = 1; i < noise_len; i++) changes += noise[i] != noise[i - 1];
            noisy = changes > NOISE / 8;
            stir(&h, noise, noise_len * sizeof(s16));
        }
        mbedtls_platform_zeroize(noise, NOISE * sizeof(s16));
        s16 *old = noise;
        noise = NULL;
        free(old);
    }
    time_t now = time(NULL);
    stir(&h, &now, sizeof(now));
    stir(&h, PersonalData, sizeof(*PersonalData));

    bool card = card_ready();
    FILE *f = card ? fopen(SEED_FILE, "rb") : NULL;
    if (f) {
        u8 seed[64];
        seeded = fread(seed, 1, sizeof(seed), f) == sizeof(seed);
        fclose(f);
        stir(&h, seed, sizeof(seed));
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
    if (!noisy && !seeded) nds_log((const u8 *)"https: no microphone noise and no seed, so its keys are weak", 60);
}

int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *got) {
    (void)data;
    static bool gathered;
    static u32 turn;
    if (!gathered) gather();
    gathered = true;
    for (*got = 0; *got < len;) {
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

// Mbed TLS asks for possible issuers of a certificate; it checks the signature and frees them.
static int find_issuer(void *ctx, const mbedtls_x509_crt *child, mbedtls_x509_crt **found) {
    (void)ctx;
    *found = NULL;
    for (const u8 *at = nds_roots;;) {
        u32 size = *(const u32 *)at;
        u16 subject = ((const u16 *)at)[2], subject_len = ((const u16 *)at)[3];
        if (!size) return 0;
        at += 8;
        if (subject_len == child->issuer_raw.len && !memcmp(at + subject, child->issuer_raw.p, subject_len)) {
            if (!*found) {
                if (!(*found = malloc(sizeof(**found)))) return MBEDTLS_ERR_X509_ALLOC_FAILED;
                mbedtls_x509_crt_init(*found);
            }
            int bad = mbedtls_x509_crt_parse_der_nocopy(*found, at, size);
            if (bad) {
                mbedtls_x509_crt_free(*found);
                free(*found);
                *found = NULL;
                return bad;
            }
        }
        at += (size + 3) & ~3;
    }
}

// ---- connections ----

struct Tls { mbedtls_ssl_context ssl; int fd; };
static mbedtls_ssl_config config;

static int tls_out(void *ctx, const unsigned char *data, size_t len) {
    int fd = ((Tls *)ctx)->fd;
    if (!ready_to(fd, POLLOUT, 0)) return MBEDTLS_ERR_SSL_WANT_WRITE;
    int n = send(fd, data, len, 0);
    return n > 0 ? n : MBEDTLS_ERR_SSL_CONN_EOF;
}
static int tls_in(void *ctx, unsigned char *out, size_t room) {
    int fd = ((Tls *)ctx)->fd;
    if (!ready_to(fd, POLLIN, 0)) return MBEDTLS_ERR_SSL_WANT_READ;
    int n = recv(fd, out, room, 0);
    return n >= 0 ? n : MBEDTLS_ERR_SSL_CONN_EOF;
}

static bool configure(void) {
    static bool ready;
    // ChaCha20 first: the DS has no AES hardware it can use here, and ChaCha20 is quicker without.
    static const int suites[] = {
        MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256, MBEDTLS_TLS1_3_AES_128_GCM_SHA256, MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, 0,
    };
    if (ready) return true;
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    mbedtls_ssl_config_init(&config);
    if (mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) return false;
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_cb(&config, find_issuer, NULL);
    mbedtls_ssl_conf_rng(&config, mbedtls_psa_get_random, MBEDTLS_PSA_RANDOM_STATE);
    mbedtls_ssl_conf_ciphersuites(&config, suites);
    return ready = true;
}

// Wait for the network when Mbed TLS asks to; false when it wants something else or time ran out.
static bool again(const Tls *t, int result) {
    alive();
    if (result == MBEDTLS_ERR_SSL_WANT_READ) return ready_to(t->fd, POLLIN, 15000);
    if (result == MBEDTLS_ERR_SSL_WANT_WRITE) return ready_to(t->fd, POLLOUT, 15000);
    return result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET;
}

static const char *refusal(const Tls *t, int result) {
    static char other[40];
    u32 flags = mbedtls_ssl_get_verify_result(&t->ssl);
    if (flags && flags != (u32)-1) {
        if (flags & MBEDTLS_X509_BADCERT_FUTURE) return "certificate not valid yet: is the console's clock right?";
        if (flags & MBEDTLS_X509_BADCERT_EXPIRED) return "certificate expired: is the console's clock right?";
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) return "certificate is for another host";
        return "certificate not trusted";
    }
    if (result == MBEDTLS_ERR_SSL_ALLOC_FAILED || result == MBEDTLS_ERR_X509_ALLOC_FAILED || result == MBEDTLS_ERR_MPI_ALLOC_FAILED)
        return "out of memory: lower heap_kb";
    if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) return "no answer in time";
    snprintf(other, sizeof(other), "TLS failed (-0x%04x)", -result);
    return other;
}

static Tls *handshake(int fd, const char *host) {
    // Without a date no certificate can be checked, and an unset clock says 2000.
    if (time(NULL) < 1767225600) { problem = "set the console's date and time"; return NULL; }
    if (!configure()) { problem = "TLS did not start: lower heap_kb"; return NULL; }
    Tls *t = calloc(1, sizeof(*t));
    if (!t) { problem = "out of memory: lower heap_kb"; return NULL; }
    t->fd = fd;
    mbedtls_ssl_init(&t->ssl);
    int result = mbedtls_ssl_setup(&t->ssl, &config);
    if (!result) result = mbedtls_ssl_set_hostname(&t->ssl, host);
    if (!result) {
        mbedtls_ssl_set_bio(&t->ssl, t, tls_out, tls_in, NULL);
        while ((result = mbedtls_ssl_handshake(&t->ssl)) && again(t, result)) {}
    }
    if (!result) return t;
    problem = refusal(t, result);
    mbedtls_ssl_free(&t->ssl);
    free(t);
    return NULL;
}

// ---- a stack of its own ----

// Mbed TLS went 3.5 KB deep with TLS 1.2 and 1.3 and chains of RSA and P-256 or P-384 certificates, and by
// its code can go 4.5 KB or more: on the program's stack that would push the game out of fast memory.
// Nothing here calls itself, so one stack is enough. Other threads run while this one waits, on their own.
#define DEEP_KB 32
static u32 deep[DEEP_KB * 256] __attribute__((aligned(32)));
__attribute__((naked, noipa)) static int run_on(void *top, int (*work)(void *), void *with) {
    __asm__("push {r4, lr}\n mov r4, sp\n mov sp, r0\n mov r0, r2\n blx r1\n mov sp, r4\n pop {r4, pc}\n");
}
static int deeply(int (*work)(void *), void *with) {
    if (!deep[0]) for (u32 i = 0; i < DEEP_KB * 256; i++) deep[i] = UNTOUCHED;
    int answer = run_on(deep + DEEP_KB * 256, work, with);
    for (int i = 0; i < 8; i++) if (deep[i] != UNTOUCHED) stop("stack overflow", "in HTTPS, which should not");
    return answer;
}
// Whoever develops sees in the log how deep it has been, each time that is deeper than before.
static void say_depth(void) {
    static u32 said;
    u32 spare = 0;
    while (spare < DEEP_KB * 256 && deep[spare] == UNTOUCHED) spare++;
    u32 used = sizeof(deep) - spare * 4;
    if (used <= said) return;
    said = used;
    char how[48];
    snprintf(how, sizeof(how), "https stack used %lu of %lu", used, (u32)sizeof(deep));
    nds_log((const u8 *)how, strlen(how));
}

typedef struct { int fd; const char *host; Tls *t; u8 *data; u32 len; } Call;

static int open_now(void *with) {
    Call *c = with;
    // The player waits for this, so a DSi does it at full speed.
    bool dsi = isDSiMode(), fast = dsi && setCpuClock(true);
    c->t = handshake(c->fd, c->host);
    if (dsi) setCpuClock(fast);
    return 0;
}

static int send_now(void *with) {
    Call *c = with;
    Tls *t = c->t;
    const u8 *data = c->data;
    u32 len = c->len;
    while (len) {
        int n = mbedtls_ssl_write(&t->ssl, data, len);
        if (n > 0) { data += n; len -= n; }
        else if (!again(t, n)) return false;
    }
    return true;
}

static int receive_now(void *with) {
    Call *c = with;
    Tls *t = c->t;
    while (1) {
        int n = mbedtls_ssl_read(&t->ssl, c->data, c->len);
        if (n > 0) return n;
        if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) return LINK_EMPTY;
        // Only a goodbye proves that nobody cut the connection short.
        return n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? LINK_ENDED : LINK_CUT;
    }
}

static int close_now(void *with) {
    Tls *t = ((Call *)with)->t;
    mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    free(t);
    return 0;
}

Tls *tls_open(int fd, const char *host) {
    Call c = {.fd = fd, .host = host};
    deeply(open_now, &c);
    say_depth();
    return c.t;
}
bool tls_send(Tls *t, const u8 *data, u32 len) { return deeply(send_now, &(Call){.t = t, .data = (u8 *)data, .len = len}); }
int tls_receive(Tls *t, u8 *out, u32 room) { return deeply(receive_now, &(Call){.t = t, .data = out, .len = room}); }
void tls_close(Tls *t) { deeply(close_now, &(Call){.t = t}); say_depth(); }
