# Mbed TLS for the DS's ARM9, and the web's trusted roots in the form sdk/runtime/arm9/tls.c reads.
# Games get both only with https = true. The settings follow BlocksDS's own port
# (github.com/blocksds/packages); sdk/runtime/arm9/tls.c supplies the clock and the random numbers.
{ stdenvNoCC, fetchurl, perl, cacert, blocksds }:
stdenvNoCC.mkDerivation rec {
  pname = "mbedtls-nds";
  version = "3.6.8";
  src = fetchurl {
    url = "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${version}/mbedtls-${version}.tar.bz2";
    hash = "sha256-vFS4GOh/ScCzKB3YXSStrt4OY7ToIuP71JwAWji5WVs=";
  };
  nativeBuildInputs = [ perl ];
  dontConfigure = true;
  dontFixup = true;
  buildPhase = ''
    cp ${./mbedtls_nds.h} include/mbedtls_nds.h
    cp ${./tls13.h} include/tls13.h
    cd library
    printf '%s\n' *.c | grep -v '^ssl_tls12_' | xargs -P $NIX_BUILD_CORES -n 1 \
      ${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-gcc \
      -marm -mcpu=arm946e-s+nofp -std=gnu17 -O2 -ffunction-sections -fdata-sections -D__NDS__ -DARM9 \
      -specs=${blocksds.variables.BLOCKSDS}/sys/crts/ds_arm9.specs \
      -I../include '-DMBEDTLS_USER_CONFIG_FILE="mbedtls_nds.h"' -c
    ${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-ar rcs libmbedtls.a *.o
    ${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm -u x509_crt.o > clock-symbols
    grep -q ' U nds_mbed_time$' clock-symbols
    # Reject an upstream config change that brings the old protocol back.
    ${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm --defined-only libmbedtls.a > symbols
    grep -q ' T mbedtls_ssl_tls13_handshake_client_step$' symbols
    if grep -Eq ' [tT] .*tls(12|1_2)| T mbedtls_ssl_handshake_client_step$' symbols; then
      echo "unexpected legacy TLS client in ARM9 library" >&2
      exit 1
    fi
    cd ..
    perl ${./roots.pl} ${cacert}/etc/ssl/certs/ca-bundle.crt roots.bin
  '';
  installPhase = ''
    mkdir -p $out/lib
    cp library/libmbedtls.a $out/lib/
    cp -r include $out/
    cp roots.bin LICENSE $out/
  '';
}
