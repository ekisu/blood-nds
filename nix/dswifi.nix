# DSWifi for programs with dsi = true: the same library with room for more data on its way, more
# sockets and fewer copies (dswifi.patch), and the ARM7 side that goes with it. The sizes are fixed
# when it is compiled, and both processors must agree on them. They take about 500 KB, which only a
# DSi has to spare, so other games keep the SDK's own build.
{ stdenvNoCC, fetchFromGitHub, fetchurl, blocksds }:
let
  # libnds v2.1.0-blocks
  tmio = fetchurl {
    url = "https://raw.githubusercontent.com/blocksds/libnds/0a32e336bf76f08b1e8dfd55d7fda7365d031dff/source/arm7/tmio.twl.c";
    hash = "sha256-hFthJaK4sKsgkcawa1U+pZZ2SHVNxtOhKRMdvTf0sls=";
  };
in
stdenvNoCC.mkDerivation {
  pname = "dswifi-dsi";
  version = "2.1.0"; # the same as in blocksds.nix
  src = fetchFromGitHub {
    owner = "blocksds";
    repo = "dswifi";
    rev = "6fa25cba647588d51a2511c3772609d1b8546ae0"; # v2.1.0-blocks
    hash = "sha256-xIXRZ/lBeAM4RQTwj0yA9RhLOA49zxU19W2OGEzvx+c=";
    fetchSubmodules = true;
  };
  patches = [ ./dswifi.patch ];
  passthru.tmio = tmio; # tests/tmio
  dontConfigure = true;
  dontFixup = true; # stripping would break the ARM libraries
  buildPhase = ''
    runHook preBuild
    export BLOCKSDS=${blocksds.variables.BLOCKSDS} WONDERFUL_TOOLCHAIN=${blocksds.variables.WONDERFUL_TOOLCHAIN}
    bin=${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
    sdk=${blocksds.variables.BLOCKSDS}
    common="-std=gnu23 -O2 -ffunction-sections -fdata-sections -fwrapv -fno-strict-aliasing -D__NDS__ \
      -I$sdk/libs/libnds/include -Iinclude -Isource"
    arm9="$common -DARM9 -marm -mcpu=arm946e-s+nofp -specs=$sdk/sys/crts/ds_arm9.specs \
      -DDSWIFI_ENABLE_LWIP -Ilwip/include -Isource/arm9/lwip/include"
    arm7="$common -DARM7 -mthumb -mcpu=arm7tdmi -specs=$sdk/sys/crts/ds_arm7.specs \
      -Imbedtls/include -Isource/arm7/twl/crypto -I$sdk/libs/maxmod/include"
    cp ${../runtime/arm7.c} source/arm7/main.c
    cp ${../runtime/wpa_keys.h} source/arm7/twl/ath/wpa_keys.h
    compile() { # FLAGS INTO FOLDERS...
      local flags=$1 into=$2; shift 2
      mkdir -p $into
      find "$@" -name '*.[cs]' | while read -r f; do echo "$f $into/$(echo "$f" | tr / _).o"; done |
        xargs -P $NIX_BUILD_CORES -L 1 sh -c "$bin-gcc $flags -x \$(case \$0 in *.s) echo assembler-with-cpp ;; *) echo c ;; esac) -c \$0 -o \$1"
    }
    # Rebuild just the DSi TMIO driver from this SDK's libnds release. Link
    # it with the other objects so the old member of libnds7.a stays out.
    mkdir -p o7
    patch --fuzz=0 -o tmio.twl.c ${tmio} < ${./libnds-tmio.patch}
    $bin-gcc $arm7 -Os -DNDEBUG -masm-syntax-unified -c tmio.twl.c -o o7/tmio.twl.c.o
    compile "$arm9" o9 source/arm9 source/common lwip/source
    compile "$arm7" o7 source/arm7 source/common mbedtls/library
    $bin-ar rcs libdswifi9.a o9/*.o
    $bin-gcc $arm7 o7/*.o -L$sdk/libs/libnds/lib -L$sdk/libs/maxmod/lib -Wl,--gc-sections \
      -Wl,--start-group -lmm7 -lnds7 -lc -Wl,--end-group -o arm7.elf
    runHook postBuild
  '';
  installPhase = ''
    mkdir -p $out/lib
    cp libdswifi9.a $out/lib/
    cp arm7.elf $out/
    cp -r include $out/
  '';
}