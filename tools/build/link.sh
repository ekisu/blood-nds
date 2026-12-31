# link.sh game|lab|console : compile C with BlocksDS and pack a ROM. Runs inside build/.
#   game  the runtime, the program in blood.o and the generated headers in gen/
#   lab   the lab app
#   console  the runtime alone, for tests that run on a computer (sdk/runtime/arm9/console.c)
set -e
home=$(cd "$(dirname "$0")/../.." && pwd)
src=$home/sdk/runtime/arm9
gcc=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-gcc
sdk=$BLOCKSDS
arm7=$sdk/sys/arm7/main_core/arm7_dswifi_maxmod.elf wifi=$sdk/libs/dswifi
runtime="$src/runtime.c $src/video.c $src/space.c $src/audio.c $src/device.c $src/net.c $src/ui.c $src/float.c gen/assets.c"
case $1 in
  game) inputs="$runtime blood.o" icon=gen/icon.bmp banner=$(cat gen/banner.txt) ;;
  console) inputs="$runtime $src/console.c" icon= banner="blood-nds tests" ;;
  lab) inputs=$home/apps/lab/lab.c icon= banner="blood-nds lab" ;;
esac
# Only in the ROM of lab play: one more object, even empty, moves code in the others.
if [ "$1" = game ] && grep -q NDS_PLAY gen/config.h; then inputs="$inputs $src/play.c"; fi
if [ "$1" = game ]; then for f in ../c/*.c; do [ ! -f "$f" ] || inputs="$inputs $f"; done; fi # the game's own
https=
if [ "$1" != lab ] && [ -n "${BLOOD_NDS_TLS:-}" ]; then
  printf '.section .rodata.nds_roots, "a"\n.balign 4\n.global nds_roots\nnds_roots:\n.incbin "%s/roots.bin"\n' "$BLOOD_NDS_TLS" > gen/roots.s
  inputs="$inputs $src/tls.c gen/roots.s $BLOOD_NDS_TLS/lib/libmbedtls.a"
  https="-DNDS_HTTPS -I$BLOOD_NDS_TLS/include -DMBEDTLS_USER_CONFIG_FILE=\"mbedtls_nds.h\""
fi
specs=ds_arm9 pack=
# A DSi has memory for the larger DSWifi of nix/dswifi.nix. The lab, always on a DSi, has it too.
if [ "$1" = lab ] || [ -n "${BLOOD_NDS_DSI:-}" ]; then
  # 15 MB of memory, and only a DSi opens it
  specs=dsi_arm9 pack="-uc 3" wifi=$BLOOD_NDS_WIFI arm7=$BLOOD_NDS_WIFI/arm7.elf
fi
# What nitro:/ has: the game's files and what gen/ puts there.
dirs=
if [ "$1" != lab ]; then for d in "${BLOOD_NDS_ASSETS:-../assets}/files" gen/rom; do [ ! -d "$d" ] || dirs="$dirs $d"; done; fi
[ -z "$dirs" ] || pack="$pack -d$dirs"
[ -f "$icon" ] || icon=$sdk/sys/icon.bmp
flags="-marm -mcpu=arm946e-s+nofp -std=gnu17 -O2 -Wall -ffunction-sections -fdata-sections \
  -D__NDS__ -DARM9 -Igen -I$src -I$home/sdk/runtime/shared -I$sdk/libs/libnds/include -I$wifi/include -I$sdk/libs/maxmod/include \
  -specs=$sdk/sys/crts/$specs.specs $https ${BLOOD_NDS_LAB_EMU:+-DNDS_EMU}"

# Most C is the same in every ROM, so its objects are kept, for all games. The key is everything that
# decides one: the compiler, its options and the source with all it includes.
cache=${XDG_CACHE_HOME:-$HOME/.cache}/blood-nds/objects
mkdir -p "$cache" 2>/dev/null && [ -w "$cache" ] || cache=
compiler=$("$gcc" --version; cat "$sdk/sys/crts/$specs.specs")
# object SOURCE OUT
object() {
  key=
  if [ -n "$cache" ]; then
    # shellcheck disable=SC2086
    "$gcc" $flags -E -P "$1" -o "$2.i" || return 1
    # What .incbin brings is not in there.
    grep -q incbin "$2.i" || key=$({ echo "$compiler $flags"; cat "$2.i"; } | sha256sum | cut -d' ' -f1)
    rm "$2.i"
    if [ -n "$key" ] && cp "$cache/$key.o" "$2" 2>/dev/null; then touch -c "$cache/$key.o"; return 0; fi
  fi
  # shellcheck disable=SC2086
  "$gcc" $flags -c "$1" -o "$2" 2> "$2.said" || { cat "$2.said" >&2; return 1; }
  # A warning should show in every build, so what has one is not kept.
  if [ -s "$2.said" ]; then cat "$2.said" >&2
  elif [ -n "$key" ]; then cp "$2" "$cache/$key.$$" && mv "$cache/$key.$$" "$cache/$key.o"; fi
}
rm -rf objects
mkdir objects
objects= waiting= n=0
for f in $inputs; do
  case $f in
    *.c)
      n=$((n + 1))
      object "$f" "objects/$n.o" &
      waiting="$waiting $!" objects="$objects objects/$n.o" ;;
    *) objects="$objects $f" ;;
  esac
done
for p in $waiting; do wait "$p" || failed=1; done
[ -z "${failed:-}" ] || exit 1
[ -z "$cache" ] || find "$cache" -type f -mtime +30 -delete 2>/dev/null || true

wrap="-Wl,--wrap=wifi_lwip_init,--wrap=sys_mark_tcpip_thread" # see wifi.h
[ "$1" = lab ] || wrap="$wrap,--wrap=fatInitLookupCache" # see device.c
# Fast memory holds data and, in what is left, the stack. The runtime's data fits in the first size, and
# the others are for a game's own C.
link() {
  # shellcheck disable=SC2086 # flags and objects are lists
  "$gcc" $flags $objects -L"$sdk/libs/libnds/lib" -L"$wifi/lib" -L"$sdk/libs/maxmod/lib" \
    -Wl,--gc-sections $wrap -Wl,--defsym=__dtcm_data_size="$1" -Wl,--start-group -ldswifi9 -lmm9 -lnds9 -lc -Wl,--end-group -Wl,-Map="objects/map" -o "$2.elf" 2> objects/link.said
}
for data in 2048 4096 8192; do
  if link $data "$1"; then linked=1; break; fi
  grep -q 'DTCM data overflow' objects/link.said || break
done
cat objects/link.said >&2
[ -n "${linked:-}" ] || exit 1
# Main memory is slow, and the cache in front of it holds 8 KB of code. What a program runs the most goes to
# the fast code memory it leaves empty: see tools/build/fast.
# faster NAME
faster() {
  perl "$(dirname "$0")/fast" objects/map > objects/fast || return 1
  [ -s objects/fast ] || return 0 # the game fills it
  bin=${gcc%gcc}
  while read -r file section new; do
    case $file in
      *\)) # in an archive: take it out
        member=${file##*\(} member=${member%\)} file=${file%\(*}
        if [ ! -f "objects/$member" ]; then
          (cd objects && "${bin}ar" x "$file" "$member") || return 1
          objects="$objects objects/$member"
        fi
        file=$member ;;
    esac
    printf '%s\n' "--rename-section $section=$new" >> "objects/$(basename "$file").moves"
  done < objects/fast
  moved=
  for f in $objects; do
    o=objects/$(basename "$f")
    if [ -f "$o.moves" ]; then "${bin}objcopy" "@$o.moves" "$f" "$o.fast" || return 1; f=$o.fast; fi
    moved="$moved $f"
  done
  objects=$moved
  link "$data" objects/fast && mv objects/fast.elf "$1.elf"
}
[ "$1" != game ] || faster "$1" || echo "blood-nds: nothing was moved to fast code memory" >&2
# shellcheck disable=SC2086 # pack is a list
"$sdk/tools/ndstool/ndstool" -c "$1.nds" -9 "$1.elf" -7 "$arm7" -b "$icon" "$banner" $pack > /dev/null
