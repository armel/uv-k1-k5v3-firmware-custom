#!/usr/bin/env bash
# Build one app blob (.app). Invoked by ../../../compile-app.sh inside
# the uvk1-uvk5v3 Docker image, run from this app's directory. Everything is
# derived from the directory name; only APP_NAME - the human label baked into
# the 64-byte blob header - is per-app. The .app file is named after it (spaces
# stripped), so "Broadcast FM" -> BroadcastFM.app.
set -euo pipefail

APP="$(basename "$PWD")"            # breakout, foxhunt, beacon, fm, ...
APP_NAME="POCSAG BK"                  # <-- the only per-app line
APP_VER="0.3"
APP_API_MIN=5                       # rec_log: the history in flash
APP_VMA=${APP_VMA:-0x20000280}      # pinned app VMA (Core/py32f071xb.ld)
# USB_DUMP=1: the debug build, every batch read to the USB-C port
# (test/usb_dump.py), "POCSAG BK USB" 0.3d. It needs the serial service.
DEFS=""; REQUIRE=""
if [ "${USB_DUMP:-0}" = 1 ]; then
  APP_NAME="POCSAG BK USB"; APP_VER="${APP_VER}d"; DEFS="-DUSB_DUMP"; REQUIRE="--require serial"
fi
OUT="${APP_NAME// /}"               # blob basename ("Broadcast FM" -> BroadcastFM)

CC=/opt/toolchain/bin/arm-none-eabi-gcc
OBJCOPY=/opt/toolchain/bin/arm-none-eabi-objcopy
command -v arm-none-eabi-gcc >/dev/null 2>&1 && { CC=arm-none-eabi-gcc; OBJCOPY=arm-none-eabi-objcopy; }

# GCC 13 supports -Oz: prioritize app size over instruction count.
CFLAGS="-mcpu=cortex-m0plus -mthumb -Oz -fno-jump-tables -std=gnu11 -ffreestanding -fno-builtin -fno-common \
  -fomit-frame-pointer -ffunction-sections -fdata-sections -Wall -Wextra $DEFS"
LDFLAGS="-nostdlib -nostartfiles -T app.ld -Wl,--defsym,APP_VMA=${APP_VMA} \
  -Wl,--gc-sections -Wl,-Map=${APP}.map -Wl,--build-id=none -Wl,--no-warn-rwx-segments"

rm -f ./*.app ./*.elf ./*.bin        # drop stale artifacts so discovery is unambiguous

step() { printf '\r  🔨 %-13s [%d/4] %-8s' "$APP_NAME" "$1" "$2"; }
trap 'printf "\r  ❌ %-13s build failed            \n" "$APP_NAME"' ERR

step 1 assets  ; APP_VER="$APP_VER" python3 ./gen_assets.py "${APP}_assets.bin" "${APP}_assets.h"
# A failed link (4 KiB overflow) leaves no ELF: keep an object to disassemble.
step 2 compile ; "$CC" $CFLAGS $LDFLAGS "${APP}_app.c" -lgcc -o "${APP}.elf" \
                   || { "$CC" $CFLAGS -c "${APP}_app.c" -o "${APP}.o"; false; }
step 3 objcopy ; "$OBJCOPY" -O binary "${APP}.elf" "${APP}.bin"
step 4 pack    ; python3 ../pack_app.py "${APP}.bin" "${OUT}.app" \
                   --name "$APP_NAME" --ver "$APP_VER" --api-min "$APP_API_MIN" --vma "${APP_VMA}" \
                   --shortcut none --log-sectors 2 $REQUIRE --assets "${APP}_assets.bin" >/dev/null
trap - ERR

BYTES=$(wc -c < "${APP}.bin")
if [ "$BYTES" -gt 4096 ]; then
  printf '\r  🚨 %-13s OVERFLOWS 4 KiB (%d B)     \n' "$APP_NAME" "$BYTES"; exit 1
fi
# --log-sectors 2: the record log takes two sectors of its own, past the code.
. ../app_report.sh
app_report "$APP_NAME" "${OUT}.app"
