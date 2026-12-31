// Game C must see the same headers and configuration as the SDK and archive.
#include <mbedtls/ssl.h>
#include <psa/crypto.h>

#if !defined(NDS_HTTPS) || !defined(MBEDTLS_SSL_PROTO_TLS1_3) || \
    defined(MBEDTLS_SSL_PROTO_TLS1_2) || defined(PSA_WANT_ALG_TLS12_PRF) || \
    !defined(MBEDTLS_PLATFORM_TIME_MACRO) || !defined(MBEDTLS_ENTROPY_HARDWARE_ALT)
#error "Missing ARM9 TLS 1.3 client profile"
#endif
_Static_assert(MBEDTLS_SSL_OUT_CONTENT_LEN == 4096, "wrong ARM9 record limit");
