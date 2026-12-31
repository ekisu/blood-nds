# Mbed TLS for ARM9. Keep the source pin and build recipe shared with non-Nix hosts.
{ stdenvNoCC, fetchurl, perl, cacert, blocksdsImage }:
let
  pin = builtins.fromJSON (builtins.readFile ./mbedtls.json);
in
stdenvNoCC.mkDerivation rec {
  pname = "mbedtls-nds";
  inherit (pin) version;
  src = fetchurl {
    url = "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${version}/mbedtls-${version}.tar.bz2";
    inherit (pin) sha256;
  };
  nativeBuildInputs = [ perl ];
  inherit (blocksdsImage.variables) WONDERFUL_TOOLCHAIN BLOCKSDS;
  dontConfigure = true;
  dontBuild = true;
  dontFixup = true;
  installPhase = ''
    bash ${./build-mbedtls.sh} "$out" ${cacert}/etc/ssl/certs/ca-bundle.crt \
      ${./mbedtls_nds.h} ${./tls13.h} ${./roots.pl} "$NIX_BUILD_CORES"
  '';
}
