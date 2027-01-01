# Use the compiler, bin2c and grit from the original SDK image. The assembled
# SDK depends on these archives, so it cannot itself be a build input here.
{ stdenv, fetchurl, blocksdsImage }:
let
  # BlocksDS v2.1.0 -> libs/libnds -> fatfs. Update the two pins together.
  rev = "0a32e336bf76f08b1e8dfd55d7fda7365d031dff";
  fatfsRev = "2b5c26e2a1eb4cdbbcb57070d49a6ebf7b60c7f9";
  fatfs = fetchurl {
    name = "wf-fatfs-${fatfsRev}.tar.gz";
    url = "https://codeload.github.com/blocksds/wf-fatfs/tar.gz/${fatfsRev}";
    hash = "sha256-JKQOAgJF8YmAc9MaQhrhvZwT5y0wjU3rw6Bt1n4QoMY=";
  };
in
assert blocksdsImage.version == "2.1.0";
stdenv.mkDerivation {
  pname = "libnds";
  inherit (blocksdsImage) version;
  src = fetchurl {
    name = "libnds-${rev}.tar.gz";
    url = "https://codeload.github.com/blocksds/libnds/tar.gz/${rev}";
    hash = "sha256-EKnVj0Nh4gQzzjtpGpxiIeXyI/TzKGMOgIhOKQkGjCU=";
  };
  postUnpack = ''
    mkdir -p "$sourceRoot/fatfs"
    tar -xf ${fatfs} --strip-components=1 -C "$sourceRoot/fatfs"
    # The upstream FatFs configuration and disk adapter use CRLF.
    sed -i 's/\r$//' "$sourceRoot"/source/arm9/libc/fatfs/{ffconf.h,diskio.c}
  '';

  patches = [
    ./patches/libnds-sd.patch
    ./patches/libnds-tmio.patch
    ./patches/libnds-power.patch
    ./patches/libnds-fatfs.patch
  ];
  patchFlags = [ "-p1" "--fuzz=0" ];

  inherit (blocksdsImage.variables) BLOCKSDS WONDERFUL_TOOLCHAIN;
  dontConfigure = true;
  enableParallelBuilding = true;
  dontFixup = true; # keep the ARM archives out of the host strip phase

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    # Only the private ARM9 replacement entry point may differ from the SDK.
    nm=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm
    exports() { "$nm" -g --defined-only "$1" | awk 'NF == 3 {print $2, $3}' | LC_ALL=C sort; }
    diff -r "$BLOCKSDS/libs/libnds/include" include
    for archive in lib/libnds{7,9}{,d}.a; do
      test -s "$archive"
      exports "$BLOCKSDS/libs/libnds/$archive" > expected
      if [[ $archive == lib/libnds9*.a ]]; then
        echo 'T nds_fat_replace' >> expected
        LC_ALL=C sort -o expected expected
      fi
      exports "$archive" > actual
      test -s expected
      diff -u expected actual
    done
    bash ${../tests/sd-read} "$PWD/source/arm9/storage/sdmmc.c"
    bash ${../tests/tmio} "$PWD/source/arm7/tmio.twl.c"
    bash ${../tests/power} "$PWD"
    bash ${../tests/fatfs} "$PWD" ${../tests/fatfs.c}
    runHook postCheck
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p "$out"
    cp -r include lib licenses "$out/"
    runHook postInstall
  '';
}
