// Memory-only TLS 1.3 client for the optional nds_tls package. The Blood layer
// leases the sole client, checks its verified path and owns all transport I/O.
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/psa_util.h>
#include <mbedtls/ssl.h>
#include <psa/crypto.h>

#if defined(MBEDTLS_SSL_PROTO_TLS1_2) || !defined(MBEDTLS_SSL_PROTO_TLS1_3)
#error "Build the Mbed TLS client with nix/tls13.h"
#endif

#ifdef ARM9
_Static_assert(sizeof(void *) == 4 && sizeof(size_t) == 4, "expected ARM9 slices");
#ifndef NDS_HTTPS
#error "nds_tls requires https = true"
#endif
// ARM9 executes game code cooperatively; no yield between testing and setting.
static bool taken;
static bool acquire(void) { if (taken) return false; taken = true; return true; }
static void release(void) { taken = false; }
#else
#include <stdatomic.h>
static atomic_flag taken = ATOMIC_FLAG_INIT;
static bool acquire(void) { return !atomic_flag_test_and_set(&taken); }
static void release(void) { atomic_flag_clear(&taken); }
#endif

#if !defined(MBEDTLS_PLATFORM_TIME_MACRO) || !defined(MBEDTLS_SSL_CLI_C) || \
    !defined(MBEDTLS_HAVE_TIME_DATE) || !defined(MBEDTLS_SSL_ALPN)
#error "nds_tls needs the SDK TLS 1.3 client, date verification and ALPN"
#endif

typedef struct {
    const uint8_t *rx;
    size_t len, used;
    uint8_t *tx;
    size_t room, sent;
} Windows;

static int take(void *ctx, unsigned char *out, size_t n) {
    Windows *b = ctx;
    if (n > b->len - b->used) n = b->len - b->used;
    if (!n) return MBEDTLS_ERR_SSL_WANT_READ;
    if (n > INT_MAX) n = INT_MAX;
    memcpy(out, b->rx + b->used, n);
    b->used += n;
    return (int)n;
}

static int put(void *ctx, const unsigned char *data, size_t n) {
    Windows *b = ctx;
    if (n > b->room - b->sent) n = b->room - b->sent;
    if (!n) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (n > INT_MAX) n = INT_MAX;
    memcpy(b->tx + b->sent, data, n);
    b->sent += n;
    return (int)n;
}

enum { MAX_PATH = 9, MAX_DER = 65536, MAX_ALPN = 512, MAX_PROTOCOLS = 8 };
typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_x509_crt roots;
    time_t utc;
    uint16_t signatures[3];
    char names[MAX_ALPN];
    const char *alpn[MAX_PROTOCOLS + 1];
    struct { uint8_t *der; size_t len; } path[MAX_PATH];
    size_t depth, bytes;
    bool checking, approved, established;
    uint32_t reads, writes;
} Client;

// Mbed TLS 3.6.8 reads mbedtls_time() while building the X.509 path,
// before its per-certificate callback. Scope the instant to one synchronous
// step on this thread. Native HTTPS and other cothreads retain their clock.
static _Thread_local const time_t *handshake_time;

time_t nds_mbed_time(time_t *out) {
    if (!handshake_time) return time(out);
    if (out) *out = *handshake_time;
    return *handshake_time;
}

static Client *client;
static uint32_t generation;

void nds_mbed_free(void) {
    Client *c = client;
    if (!c) return;
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->config);
    mbedtls_x509_crt_free(&c->roots);
    for (size_t i = 0; i < MAX_PATH; ++i) free(c->path[i].der);
    mbedtls_platform_zeroize(c, sizeof *c);
    free(c);
    client = NULL;
    release();
}

// Verification runs from the selected anchor down to the leaf. Keep copies:
// the callback arguments belong to Mbed TLS. Never clear a verification flag.
static int remember(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags) {
    Client *c = ctx;
    if (*flags) return 0;
    if (depth < 0 || depth >= MAX_PATH || !crt->raw.len || c->path[depth].der ||
        crt->raw.len > MAX_DER - c->bytes) return MBEDTLS_ERR_X509_FATAL_ERROR;
    uint8_t *copy = malloc(crt->raw.len);
    if (!copy) return MBEDTLS_ERR_X509_ALLOC_FAILED;
    memcpy(copy, crt->raw.p, crt->raw.len);
    c->path[depth].der = copy;
    c->path[depth].len = crt->raw.len;
    c->bytes += crt->raw.len;
    if (c->depth <= (size_t)depth) c->depth = (size_t)depth + 1;
    return 0;
}

static bool protocols(Client *c, const uint8_t *wire, size_t len) {
    if (len > MAX_ALPN) return false;
    size_t count = 0;
    for (size_t i = 0; i < len;) {
        size_t n = wire[i++];
        if (count == MAX_PROTOCOLS || !n || n > len - i || memchr(wire + i, 0, n)) return false;
        char *name = c->names + i - 1;
        memcpy(name, wire + i, n);
        name[n] = 0;
        c->alpn[count++] = name;
        i += n;
    }
    return !count || !mbedtls_ssl_conf_alpn_protocols(&c->config, c->alpn);
}

// No native pointers cross the ABI. A generation is never reused. Releasing
// this lease happens only after every in-flight operation has detached its BIO.
uint32_t nds_mbed_start(const uint8_t *dns, size_t len, const uint8_t *wire, size_t n,
                        const uint16_t *schemes, size_t count, int64_t utc) {
    static const int suites[] = {MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS1_3_AES_128_GCM_SHA256, MBEDTLS_TLS1_3_AES_256_GCM_SHA384, 0};
    static const uint16_t groups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, 0};
    if (!len || len > 253 || memchr(dns, 0, len) || !count || count > 2 || !acquire()) return 0;
    // Never narrow an unrepresentable instant or substitute the console date.
    if (generation == UINT32_MAX || (int64_t)(time_t)utc != utc ||
        psa_crypto_init() != PSA_SUCCESS || !(client = calloc(1, sizeof *client))) {
        release();
        return 0;
    }
    Client *c = client;
    c->utc = (time_t)utc;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->config);
    mbedtls_x509_crt_init(&c->roots);
    if (mbedtls_ssl_config_defaults(&c->config, MBEDTLS_SSL_IS_CLIENT,
            MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) goto fail;
    for (size_t i = 0; i < count; ++i) {
        if (schemes[i] != MBEDTLS_TLS1_3_SIG_ECDSA_SECP256R1_SHA256 &&
            schemes[i] != MBEDTLS_TLS1_3_SIG_RSA_PSS_RSAE_SHA256) goto fail;
        c->signatures[i] = schemes[i];
    }
    mbedtls_ssl_conf_min_tls_version(&c->config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&c->config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&c->config, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL);
    mbedtls_ssl_conf_ciphersuites(&c->config, suites);
    mbedtls_ssl_conf_groups(&c->config, groups);
    mbedtls_ssl_conf_sig_algs(&c->config, c->signatures);
    mbedtls_ssl_conf_session_tickets(&c->config, MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
    mbedtls_ssl_conf_rng(&c->config, mbedtls_psa_get_random, MBEDTLS_PSA_RANDOM_STATE);
    mbedtls_ssl_conf_authmode(&c->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->config, &c->roots, NULL);
    mbedtls_ssl_conf_verify(&c->config, remember, c);
    char host[254];
    memcpy(host, dns, len);
    host[len] = 0;
    if (!protocols(c, wire, n) || mbedtls_ssl_setup(&c->ssl, &c->config) ||
        mbedtls_ssl_set_hostname(&c->ssl, host)) goto fail;
    return ++generation;
fail:
    nds_mbed_free();
    return 0;
}

uint32_t nds_mbed_anchor(const uint8_t *der, size_t n) {
    return n && n <= MAX_DER && mbedtls_x509_crt_parse_der(&client->roots, der, n) == 0;
}

uint32_t nds_mbed_cert(uint32_t i, uint8_t *to, size_t room) {
    if (!client->checking || i >= client->depth) return 0;
    size_t n = client->path[i].len;
    if (n && n <= room) memcpy(to, client->path[i].der, n);
    return (uint32_t)n;
}

// Keep these codes in step with nds_tls/engine.blood.
enum { STEP, APPROVE, READ_ONE, WRITE, NOTIFY };
enum { BAD_MAC = -6, UNKNOWN_ISSUER, EXPIRED, NOT_YET_VALID, NAME_MISMATCH, FAILED, AGAIN, INPUT, PATH, ESTABLISHED, DATA, HANDLED, CLOSED, SENT };
static int handshake(Client *c, uint32_t *info) {
    if (c->checking || c->established) return FAILED;
    const time_t *previous = handshake_time;
    handshake_time = &c->utc;
    int r = mbedtls_ssl_handshake_step(&c->ssl);
    handshake_time = previous;
    if (r == MBEDTLS_ERR_SSL_WANT_READ) return INPUT;
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE) return AGAIN;
    if (r) {
        uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
        if (flags && flags != UINT32_MAX) {
            if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) return NAME_MISMATCH;
            if (flags & MBEDTLS_X509_BADCERT_FUTURE) return NOT_YET_VALID;
            if (flags & MBEDTLS_X509_BADCERT_EXPIRED) return EXPIRED;
            if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) return UNKNOWN_ISSUER;
        }
        return FAILED;
    }
    if (!c->approved && c->depth) {
        if (c->depth < 2 || mbedtls_ssl_is_handshake_over(&c->ssl)) return FAILED;
        c->checking = true;
        info[3] = (uint32_t)c->depth;
        return PATH;
    }
    if (!mbedtls_ssl_is_handshake_over(&c->ssl)) return AGAIN;
    if (!c->approved || mbedtls_ssl_get_verify_result(&c->ssl) != 0 ||
        mbedtls_ssl_get_version_number(&c->ssl) != MBEDTLS_SSL_VERSION_TLS1_3) return FAILED;
    info[3] = (uint32_t)mbedtls_ssl_get_ciphersuite_id_from_ssl(&c->ssl);
    const char *chosen = mbedtls_ssl_get_alpn_protocol(&c->ssl);
    if (chosen) {
        size_t i = 0;
        while (c->alpn[i] && strcmp(chosen, c->alpn[i])) ++i;
        if (!c->alpn[i]) return FAILED;
        info[4] = (uint32_t)i + 1;
    }
    c->established = true;
    return ESTABLISHED;
}

static int operate(Client *c, uint32_t op, Windows *b, uint8_t *plain, size_t room, uint32_t *info) {
    if (op == STEP) return handshake(c, info);
    if (op == APPROVE && c->checking) {
        c->checking = false;
        c->approved = true;
        return AGAIN;
    }
    if (!c->established) return FAILED;
    // Retire before the per-key record limit. No public KeyUpdate API in 3.6.8.
    const uint32_t limit = 1u << 23;
    if (op == READ_ONE && b->len && room == 16384 && ++c->reads < limit) {
        int r = mbedtls_ssl_read(&c->ssl, plain, room);
        if (r == MBEDTLS_ERR_SSL_INVALID_MAC) return BAD_MAC;
        if (b->used != b->len || mbedtls_ssl_check_pending(&c->ssl)) return FAILED;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return CLOSED;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return HANDLED;
        if (r <= 0 || (size_t)r > room) return FAILED;
        info[2] = (uint32_t)r;
        return DATA;
    }
    if (op == WRITE && b->len && b->len <= 4096 && ++c->writes < limit - 1) {
        // The supplied bytes here are plaintext. Never offer them to recv.
        size_t n = b->len;
        b->len = 0;
        int r = mbedtls_ssl_write(&c->ssl, b->rx, n);
        if (r <= 0 || (size_t)r > n || !b->sent) return FAILED;
        b->used = (size_t)r;
        return SENT;
    }
    if (op == NOTIFY && ++c->writes < limit &&
        !mbedtls_ssl_close_notify(&c->ssl) && b->sent) return SENT;
    return FAILED;
}

// The only borrowed pointers live inside this call. The caller retries full
// handshake windows; the other operations fit a single 4 KiB outgoing record.
int32_t nds_mbed_run(uint32_t op, const uint8_t *rx, size_t n, uint8_t *plain, size_t room,
                     uint8_t *tx, size_t cap, uint32_t *info, size_t fields) {
    if (!client || fields != 5 || cap < 4608 || cap > UINT32_MAX || n > 16645) return FAILED;
    Windows b = {.rx = rx, .len = n, .tx = tx, .room = cap};
    memset(info, 0, fields * sizeof *info);
    mbedtls_ssl_set_bio(&client->ssl, &b, put, take, NULL);
    int r = operate(client, op, &b, plain, room, info);
    mbedtls_ssl_set_bio(&client->ssl, NULL, NULL, NULL, NULL);
    info[0] = (uint32_t)b.used;
    info[1] = (uint32_t)b.sent;
    return r;
}
