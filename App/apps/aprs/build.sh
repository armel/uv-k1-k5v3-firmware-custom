#!/usr/bin/env bash
# Paged APRS UI. Armel owns compilation and hardware validation.
set -euo pipefail

APP="$(basename "$PWD")"
APP_NAME="APRS"
APP_VER="0.4"
APP_API_MIN=5
APP_VMA=${APP_VMA:-0x20000280}
LEAF_WIN_SIZE=0xAD4   # the largest leaf plus margin; the root gets the rest
NLEAF=7
LEAF_NAMES="rx msg tx transport edit edit-render digi" # compile-app.sh report order
OUT="${APP_NAME// /}"

CC=/opt/toolchain/bin/arm-none-eabi-gcc
OBJCOPY=/opt/toolchain/bin/arm-none-eabi-objcopy
command -v arm-none-eabi-gcc >/dev/null 2>&1 && { CC=arm-none-eabi-gcc; OBJCOPY=arm-none-eabi-objcopy; }

CFLAGS="-mcpu=cortex-m0plus -mthumb -Oz -fno-jump-tables -std=gnu11 -ffreestanding -fno-builtin -fno-common \
  -fomit-frame-pointer -ffunction-sections -fdata-sections -Wall -Wextra"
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
for leaf in rx msg tx codec modem edit edit_render digi; do
    "$CC" $CFLAGS -c "leaf_${leaf}.c" -o "leaf_${leaf}.o"
done

step 3 link
"$CC" $CFLAGS $LDFLAGS "${APP}_root.o" leaf_rx.o leaf_msg.o leaf_tx.o leaf_codec.o \
    leaf_modem.o leaf_edit.o leaf_edit_render.o leaf_digi.o -lgcc -o "${APP}.elf"

step 4 objcopy
"$OBJCOPY" -O binary -j .app "${APP}.elf" "${APP}.bin"
leaves=()
for ((i = 0; i < NLEAF; i++)); do
    "$OBJCOPY" -O binary -j ".leaf${i}" "${APP}.elf" "leaf${i}.bin"
    leaves+=(--leaf "leaf${i}.bin")
done

step 5 pack
python3 ../pack_app.py "${APP}.bin" "${OUT}.app" --name "$APP_NAME" --ver "$APP_VER" \
    --api-min "$APP_API_MIN" --vma "$APP_VMA" --win-size "$LEAF_WIN_SIZE" \
    --assets "${APP}_assets.bin" --shortcut aprs --silent-service --require cfgproxy \
    --log-sectors 1 \
    "${leaves[@]}" >/dev/null
trap - ERR

# --log-sectors 1: the record log (the APRS MSG draft) takes a sector of its
# own, past the code. Its ring erase, once in 46 saves, may lose the draft if
# the radio is switched off meanwhile: not worth a second sector.
# Its size class, root and largest leaf (app_report.sh).
. ../app_report.sh
app_report "$APP_NAME" "${OUT}.app" "${APP}.bin"
