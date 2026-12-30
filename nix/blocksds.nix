# The BlocksDS SDK for the Nix store: the official image's /opt/wonderful, with its programs
# pointed at their new home. The approach comes from github.com/pgattic/blocksds-nix (MIT).
#
# To update, set version, then digest and hashes from, for each arch (amd64, arm64):
#   nix run nixpkgs#nix-prefetch-docker -- --image-name skylyrac/blocksds --image-tag slim-vX.Y.Z --arch ARCH --json
{ lib, stdenvNoCC, dockerTools, fetchurl, jq, patchelf }:
let
  version = "2.1.0";
  # libnds v2.1.0-blocks
  sdmmc = fetchurl {
    url = "https://raw.githubusercontent.com/blocksds/libnds/0a32e336bf76f08b1e8dfd55d7fda7365d031dff/source/arm9/storage/sdmmc.c";
    hash = "sha256-S6+vyxUR0+NsUg/WyHPqnD+/2HlHH5kB6DBAci+1pPQ=";
  };
  digest = "sha256:243a60f699c532b3b3d0a56a3931c1e7226bb3d34b283c0f789a684956c01832";
  hashes = {
    x86_64-linux = "sha256-jFJpeqRHiRHw+Xn17yTnhhw9cAbVr6xZKNs4ED50jvo=";
    aarch64-linux = "sha256-o42Lrw3qm0nQxrjJpaVlpRfP1SXhRqp2fz80Dahi2EE=";
  };
in
stdenvNoCC.mkDerivation (final: {
  pname = "blocksds";
  inherit version;

  src = dockerTools.pullImage {
    imageName = "skylyrac/blocksds";
    imageDigest = digest;
    finalImageTag = "slim-v${version}";
    hash = hashes.${stdenvNoCC.hostPlatform.system};
  };

  nativeBuildInputs = [ jq patchelf ];
  dontUnpack = true;
  dontConfigure = true;
  dontBuild = true;
  dontFixup = true; # stripping would break the ARM libraries

  installPhase = ''
    mkdir image rootfs
    tar -xf $src -C image
    for layer in $(jq -r '.[0].Layers[]' image/manifest.json); do
      tar -tf image/$layer > files
      if grep -q '^opt/.*\.wh\.' files; then
        echo "a layer deletes files under /opt, which this package does not handle" >&2
        exit 1
      fi
      if grep -q '^opt/' files; then tar -xf image/$layer -C rootfs opt; fi
    done
    cp -r rootfs/opt/wonderful $out

    # The programs name /opt/wonderful/lib/ld-musl-*.so.1 as their loader.
    find $out -type f -perm -0100 | while read -r file; do
      loader=$(patchelf --print-interpreter "$file" 2>/dev/null) || continue
      case $loader in
        /opt/wonderful/*) patchelf --set-interpreter "$out/''${loader#/opt/wonderful/}" --set-rpath $out/lib "$file" ;;
      esac
    done

    # The image ships only archives. Rebuild the DSi SD driver from the same
    # libnds release and replace just that member in the ARM9 library.
    sdk=$out/thirdparty/blocksds/core
    bin=$out/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
    patch --fuzz=0 -o sdmmc.c ${sdmmc} < ${./libnds-sd.patch}
    $bin-gcc -std=gnu23 -O2 -mthumb -mcpu=arm946e-s+nofp -masm-syntax-unified \
      -D__NDS__ -DARM9 -DNDEBUG -I$sdk/libs/libnds/include -ffunction-sections \
      -fdata-sections -fwrapv -fno-strict-aliasing -c sdmmc.c -o sdmmc.c.o
    archive=$sdk/libs/libnds/lib/libnds9.a
    $bin-ar t "$archive" | grep -Fx sdmmc.c.o
    $bin-ar rcs "$archive" sdmmc.c.o
  '';

  doInstallCheck = true;
  installCheckPhase = ''
    $out/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-gcc --version
    [ "$(cat $out/thirdparty/blocksds/core/version.txt)" = v${version} ]
  '';

  # What BlocksDS expects in the environment.
  passthru.sdmmc = sdmmc; # tests/sd-read
  passthru.variables = {
    WONDERFUL_TOOLCHAIN = "${final.finalPackage}";
    BLOCKSDS = "${final.finalPackage}/thirdparty/blocksds/core";
  };

  meta = {
    description = "Nintendo DS SDK";
    homepage = "https://blocksds.skylyrac.net";
    platforms = lib.attrNames hashes;
  };
})
