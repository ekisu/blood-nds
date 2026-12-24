# Compile the runtime and pack the ROM with BlocksDS. Runs inside build/.
set -e
bin=$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin
sdk=$BLOCKSDS
"$bin/arm-none-eabi-gcc" -marm -mcpu=arm946e-s+nofp -std=gnu17 -O2 -Wall -ffunction-sections -fdata-sections \
  -D__NDS__ -DARM9 -Igen -I"$sdk/libs/libnds/include" -specs="$sdk/sys/crts/ds_arm9.specs" gen/runtime.c blood.o \
  -L"$sdk/libs/libnds/lib" -Wl,--gc-sections -Wl,--start-group -lnds9 -lc -Wl,--end-group -o game.elf
icon=gen/icon.bmp
[ -f $icon ] || icon=$sdk/sys/icon.bmp
"$sdk/tools/ndstool/ndstool" -c game.nds -9 game.elf -7 "$sdk/sys/arm7/main_core/arm7_maxmod.elf" \
  -b "$icon" "$(cat gen/banner.txt)" > /dev/null
