#!/usr/bin/env bash
# The CLI runs this from the kit's nix/ directory. Only the cache key goes to stdout.
set -euo pipefail
# Git Bash also ships runtime DLLs. Use Wonderful's versions for its compiler.
if [[ -n ${MSYSTEM:-} ]]; then
    export PATH="$(cd "$WONDERFUL_TOOLCHAIN/bin" && pwd):$PATH"
fi
kit=$PWD
cache=$1
gcc=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-gcc
key=$({
    printf '%s\n' "$WONDERFUL_TOOLCHAIN" "$BLOCKSDS"
    "$gcc" --version
    sha256sum "$BLOCKSDS/sys/crts/ds_arm9.specs" mbedtls.json mbedtls.sh \
        build-mbedtls.sh mbedtls_nds.h tls13.h roots.pl
} | sha256sum | cut -d' ' -f1)

cd "$cache"
valid() {
    [[ -s $key/SHA256SUMS ]] && (cd "$key" && sha256sum -c --quiet SHA256SUMS)
}
if valid; then printf '%s\n' "$key"; exit 0; fi

# Verify downloads before unpacking. Keep them across profile and compiler changes.
tmp=$(mktemp -d .new.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
fetch() {
    local name=$1 hash=$2 url=$3
    if [[ -f $name ]] && echo "$hash  $name" | sha256sum -c --quiet; then return; fi
    curl -fsSL --proto '=https' "$url" -o "$tmp/$name"
    echo "$hash  $tmp/$name" | sha256sum -c --quiet
    mv -f "$tmp/$name" "$name"
}
pins=$(perl -MJSON::PP -0777 -ne 'print join " ", @{decode_json($_)}{qw(version sha256 cacert cacertSha256)}' "$kit/mbedtls.json")
read -r version sha date ca_sha <<< "$pins"
src=mbedtls-$version.tar.bz2
pem=cacert-$date.pem
fetch "$src" "$sha" "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$version/$src"
fetch "$pem" "$ca_sha" "https://curl.se/ca/$pem"
tar -xjf "$src" -C "$tmp" --strip-components=1 \
    "mbedtls-$version/include" "mbedtls-$version/library" "mbedtls-$version/LICENSE"
(
    cd "$tmp"
    bash "$kit/build-mbedtls.sh" out "../$pem" \
        "$kit/mbedtls_nds.h" "$kit/tls13.h" "$kit/roots.pl" >&2
    cd out
    sha256sum lib/libmbedtls.a roots.bin include/*.h include/{mbedtls,psa}/*.h > SHA256SUMS
)
# Publish only complete trees. A concurrent successful build can win the rename.
if ! valid; then
    if [[ -d $key ]]; then mv -T "$key" "$tmp/broken"; fi
    mv -T "$tmp/out" "$key" || valid
fi
printf '%s\n' "$key"
