# link.sh game|lab|console : compile C with BlocksDS and pack a ROM. Runs inside build/.
#   game  the runtime, the program in blood.o and the generated headers in gen/
#   lab   the lab app
#   console  the runtime alone, for tests that run on a computer (runtime/console.c)
set -e
src=$BLOOD_NDS_RUNTIME
bin=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin
sdk=$BLOCKSDS
arm7=$sdk/sys/arm7/main_core/arm7_dswifi_maxmod.elf
runtime="$src/runtime.c $src/video.c $src/space.c $src/audio.c $src/device.c $src/net.c $src/ui.c gen/assets.c"
case $1 in
  game) inputs="$runtime blood.o" icon=gen/icon.bmp banner=$(cat gen/banner.txt) ;;
  console) inputs="$runtime $src/console.c" icon= banner="blood-nds tests" ;;
  lab) inputs=$src/lab.c icon= banner="blood-nds lab" ;;
esac
if [ "$1" = game ]; then for f in ../c/*.c; do [ ! -f "$f" ] || inputs="$inputs $f"; done; fi # the game's own
https=
if [ "$1" != lab ] && [ -n "${BLOOD_NDS_TLS:-}" ]; then
  printf '.section .rodata.nds_roots, "a"\n.balign 4\n.global nds_roots\nnds_roots:\n.incbin "%s/roots.bin"\n' "$BLOOD_NDS_TLS" > gen/roots.s
  inputs="$inputs $src/tls.c gen/roots.s $BLOOD_NDS_TLS/lib/libmbedtls.a"
  https="-DNDS_HTTPS -I$BLOOD_NDS_TLS/include -DMBEDTLS_USER_CONFIG_FILE=\"mbedtls_nds.h\""
fi
specs=ds_arm9 pack=
if [ -n "${BLOOD_NDS_DSI:-}" ]; then specs=dsi_arm9 pack="-uc 3"; fi # 15 MB of memory, and only a DSi opens it
# What nitro:/ has: the game's files and what gen/ puts there.
dirs=
if [ "$1" != lab ]; then for d in "${BLOOD_NDS_ASSETS:-../assets}/files" gen/rom; do [ ! -d "$d" ] || dirs="$dirs $d"; done; fi
[ -z "$dirs" ] || pack="$pack -d$dirs"
[ -f "$icon" ] || icon=$sdk/sys/icon.bmp
# shellcheck disable=SC2086 # inputs, https and pack are lists
"$bin/arm-none-eabi-gcc" -marm -mcpu=arm946e-s+nofp -std=gnu17 -O2 -Wall -ffunction-sections -fdata-sections \
  -D__NDS__ -DARM9 -Igen -I"$src" -I"$sdk/libs/libnds/include" -I"$sdk/libs/dswifi/include" -I"$sdk/libs/maxmod/include" \
  -specs="$sdk/sys/crts/$specs.specs" $https $inputs -L"$sdk/libs/libnds/lib" -L"$sdk/libs/dswifi/lib" -L"$sdk/libs/maxmod/lib" \
  -Wl,--gc-sections -Wl,--start-group -ldswifi9 -lmm9 -lnds9 -lc -Wl,--end-group -o "$1.elf"
"$sdk/tools/ndstool/ndstool" -c "$1.nds" -9 "$1.elf" -7 "$arm7" -b "$icon" "$banner" $pack > /dev/null
