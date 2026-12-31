// Mbed TLS 3.6.8: the protocol switch alone leaves TLS 1.2 derivations
// enabled in PSA. Load the standard PSA list explicitly and trim it here.
#undef MBEDTLS_SSL_PROTO_DTLS
#undef MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_PSA_CRYPTO_CONFIG
#include <psa/crypto_config.h>
#undef PSA_WANT_ALG_TLS12_PRF
#undef PSA_WANT_ALG_TLS12_PSK_TO_MS
#undef PSA_WANT_ALG_TLS12_ECJPAKE_TO_PMS
// Keep the two PBKDF2 mechanisms off as in the implicit PSA configuration.
#undef PSA_WANT_ALG_PBKDF2_AES_CMAC_PRF_128
#undef PSA_WANT_ALG_PBKDF2_HMAC

// The SDK supplies Mbed TLS's documented time hook. No clock setter or
// process-wide mutation: only the current handshake has a caller timestamp.
#include <time.h>
#define MBEDTLS_PLATFORM_TIME_MACRO nds_mbed_time
time_t nds_mbed_time(time_t *out);
