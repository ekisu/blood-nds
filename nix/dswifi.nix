# DSWifi for programs with dsi = true: the same library with room for more data on its way, more
# sockets and fewer copies (dswifi.patch), and the ARM7 side that goes with it. The sizes are fixed
# when it is compiled, and both processors must agree on them. They take about 500 KB, which only a
# DSi has to spare, so other games keep the SDK's own build.
{ stdenvNoCC, fetchFromGitHub, blocksds }:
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
    cp ${../sdk/runtime/arm7/arm7.c} source/arm7/main.c
    cp ${../sdk/runtime/arm7/wpa_keys.h} source/arm7/twl/ath/wpa_keys.h
    compile() { # FLAGS INTO FOLDERS...
      local flags=$1 into=$2; shift 2
      mkdir -p $into
      find "$@" -name '*.[cs]' | while read -r f; do echo "$f $into/$(echo "$f" | tr / _).o"; done |
        xargs -P $NIX_BUILD_CORES -L 1 sh -c "$bin-gcc $flags -x \$(case \$0 in *.s) echo assembler-with-cpp ;; *) echo c ;; esac) -c \$0 -o \$1"
    }
    compile "$arm9" o9 source/arm9 source/common lwip/source
    compile "$arm7" o7 source/arm7 source/common mbedtls/library
    $bin-ar rcs libdswifi9.a o9/*.o
    # Applications with their own entry supply main. Keep the prelinked
    # core exactly as before for the Lab and existing games.
    objects=()
    for f in o7/*.o; do
      if [ "$f" != o7/source_arm7_main.c.o ]; then objects+=("$f"); fi
    done
    $bin-ar rcs libdswifi7.a "''${objects[@]}"
    # WPA2 key exchange runs inside the card interrupt. A DSi prototype used
    # 2,064 bytes on the 2,048-byte user handler stack.
    $bin-gcc $arm7 o7/*.o -L$sdk/libs/libnds/lib -L$sdk/libs/maxmod/lib -Wl,--gc-sections \
      -Wl,--defsym=__irq_user_stack_size=8192 \
      -Wl,--start-group -lmm7 -lnds7 -lc -Wl,--end-group -o arm7.elf
    runHook postBuild
  '';

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    # Check the actual interval reserved by the linker for user IRQ handlers.
    nm=${blocksds.variables.WONDERFUL_TOOLCHAIN}/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm
    top() { "$nm" arm7.elf | awk -v symbol="$1" '$3 == symbol { print "0x" $1 }'; }
    irq=$(top __sp_irq_user)
    svc=$(top __sp_svc)
    if [ -z "$irq" ] || [ -z "$svc" ] || [ "$((irq - svc))" -ne 8192 ]; then
      echo "Expected an 8 KiB ARM7 handler stack: __sp_irq_user=$irq __sp_svc=$svc" >&2
      exit 1
    fi
    runHook postCheck
  '';

  installPhase = ''
    mkdir -p $out/lib
    cp libdswifi7.a libdswifi9.a $out/lib/
    cp arm7.elf $out/
    cp -r include $out/
  '';
}