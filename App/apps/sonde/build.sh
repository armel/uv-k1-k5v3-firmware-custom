#!/usr/bin/env bash
# Paged Sonde overlay: the M10, M20, MRZ and RS41 decoders in one app. The
# decoders are the former apps' sources (../sonde*/dec*.c), included by the
# leaves. Invoked by ../../../compile-app.sh in the overlay build image;
# Armel owns compilation and hardware validation.
set -euo pipefail

APP="$(basename "$PWD")"
APP_NAME="Sonde"
APP_VER="1.0"
APP_API_MIN=5                       # leaf_load
APP_VMA=${APP_VMA:-0x20000280}
LEAF_WIN_SIZE=0x880                 # 2176 B: root <= 1920 B (4096 - window)
NLEAF=5
LEAF_NAMES="ui m10 m20 mrz rs41"    # compile-app.sh's report, leaf order
OUT="${APP_NAME// /}"

CC=/opt/toolchain/bin/arm-none-eabi-gcc
OBJCOPY=/opt/toolchain/bin/arm-none-eabi-objcopy
command -v arm-none-eabi-gcc >/dev/null 2>&1 && { CC=arm-none-eabi-gcc; OBJCOPY=arm-none-eabi-objcopy; }

CFLAGS="-mcpu=cortex-m0plus -mthumb -Os -fno-jump-tables -fno-tree-loop-distribute-patterns -std=gnu11 \
  -ffreestanding -fno-builtin -fno-common -fomit-frame-pointer -ffunction-sections -fdata-sections -Wall -Wextra"
LDFLAGS="-nostdlib -nostartfiles -T app.ld -Wl,--defsym,APP_VMA=${APP_VMA} \
  -Wl,--defsym,LEAF_WIN_SIZE=${LEAF_WIN_SIZE} -Wl,--gc-sections -Wl,-Map=${APP}.map \
  -Wl,--build-id=none -Wl,--no-warn-rwx-segments"

rm -f ./*.app ./*.elf ./*.bin ./*.o

step() { printf '\r  🔨 %-13s [%d/5] %-8s' "$APP_NAME" "$1" "$2"; }
trap 'printf "\r  ❌ %-13s build failed            \n" "$APP_NAME"' ERR

step 1 assets
python3 ./gen_assets.py "${APP}_assets.bin" "${APP}_assets.h"

step 2 compile
"$CC" $CFLAGS -c "${APP}_app.c" -o "${APP}_root.o"
objs=("${APP}_root.o")
for ((i = 0; i < NLEAF; i++)); do
    "$CC" $CFLAGS -c "leaf$i.c" -o "leaf$i.o"
    objs+=("leaf$i.o")
done

step 3 link
"$CC" $CFLAGS $LDFLAGS "${objs[@]}" -lgcc -o "${APP}.elf"

step 4 objcopy
"$OBJCOPY" -O binary -j .app "${APP}.elf" "${APP}.bin"
leaves=()
for ((i = 0; i < NLEAF; i++)); do
    "$OBJCOPY" -O binary -j ".leaf$i" "${APP}.elf" "leaf$i.bin"
    leaves+=(--leaf "leaf$i.bin")
done

step 5 pack
python3 ../pack_app.py "${APP}.bin" "${OUT}.app" --name "$APP_NAME" --ver "$APP_VER" \
    --api-min "$APP_API_MIN" --vma "$APP_VMA" --win-size "$LEAF_WIN_SIZE" \
    --shortcut none --assets "${APP}_assets.bin" "${leaves[@]}" >/dev/null
trap - ERR

# Aligned with the classic apps' line (its name field gives the fifth digit
# its column, "of  4 KiB" there matches "of 12 KiB"), then the parts: the
# root against the overlay minus the leaf window, the largest leaf against
# the window.
ROOT=$(wc -c < "${APP}.bin")
CODE=$(od -An -tu4 -j8 -N4 "${OUT}.app" | tr -d ' ')   # app_header_t.code_size
WIN=$((LEAF_WIN_SIZE)); BIG=0
for ((i = 0; i < NLEAF; i++)); do
    size=$(wc -c < "leaf$i.bin"); [ "$size" -gt "$BIG" ] && BIG=$size
done
printf '\r  ✅ %-12s %5d B  (%3d%% of 12 KiB)  ->  %s.app   (big slot · paged · root %d/%d B · %d leaves, largest %d/%d B)\n' \
       "$APP_NAME" "$CODE" "$(( CODE * 100 / 12288 ))" "$OUT" "$ROOT" "$((4096 - WIN))" "$NLEAF" "$BIG" "$WIN"
