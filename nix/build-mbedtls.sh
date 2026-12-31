#!/usr/bin/env bash
# Run in a fresh Mbed TLS release tree, both in Nix and in a checkout.
set -euo pipefail
out=$1
pem=$2
arm=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
cp "$3" include/mbedtls_nds.h
cp "$4" include/tls13.h
(
    cd library
    printf '%s\n' *.c | grep -v '^ssl_tls12_' | xargs -P "${6:-1}" -n 1 \
        "$arm-gcc" -marm -mcpu=arm946e-s+nofp -std=gnu17 -O2 \
        -ffunction-sections -fdata-sections -D__NDS__ -DARM9 \
        -specs="$BLOCKSDS/sys/crts/ds_arm9.specs" \
        -I../include '-DMBEDTLS_USER_CONFIG_FILE="mbedtls_nds.h"' -c
    "$arm-ar" rcsD libmbedtls.a *.o
    "$arm-nm" -u x509_crt.o | tr -d '\r' > clock-symbols
    grep -q ' U nds_mbed_time$' clock-symbols
    "$arm-nm" --defined-only libmbedtls.a | tr -d '\r' > symbols
    grep -q ' T mbedtls_ssl_tls13_handshake_client_step$' symbols
    if grep -Eq ' [tT] .*tls(12|1_2)| T mbedtls_ssl_handshake_client_step$' symbols; then
        echo "unexpected legacy TLS client in ARM9 library" >&2
        exit 1
    fi
)
mkdir -p "$out/lib"
cp library/libmbedtls.a "$out/lib/"
cp -r include LICENSE "$out/"
perl "$5" "$pem" "$out/roots.bin"
