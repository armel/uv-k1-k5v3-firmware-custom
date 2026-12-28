#!/usr/bin/env bash
# Paged Bad Apple app: a decoder root, the film's first 64 KiB in the assets
# and the remaining video, melody and guard in data leaves (gen_leaves.py).
# Armel owns compilation and hardware validation.
set -euo pipefail

APP="$(basename "$PWD")"
APP_NAME="Bad Apple"
APP_VER="1.1"
APP_API_MIN=5                       # leaf_load (paged apps), blit_page
APP_VMA=${APP_VMA:-0x20000280}
LEAF_WIN_SIZE=0x800                 # 2048 B: 57 video leaves + melody + guard, 2 KiB for the root
OUT="${APP_NAME// /}"

CC=/opt/toolchain/bin/arm-none-eabi-gcc
OBJCOPY=/opt/toolchain/bin/arm-none-eabi-objcopy
command -v arm-none-eabi-gcc >/dev/null 2>&1 && { CC=arm-none-eabi-gcc; OBJCOPY=arm-none-eabi-objcopy; }

CFLAGS="-mcpu=cortex-m0plus -mthumb -Os -fno-jump-tables -fno-tree-loop-distribute-patterns -std=gnu11 \
  -ffreestanding -fno-builtin -fno-common \
  -fomit-frame-pointer -ffunction-sections -fdata-sections -Wall -Wextra"
LDFLAGS="-nostdlib -nostartfiles -T app.ld -Wl,--defsym,APP_VMA=${APP_VMA} \
  -Wl,--defsym,LEAF_WIN_SIZE=${LEAF_WIN_SIZE} \
  -Wl,--gc-sections -Wl,-Map=${APP}.map -Wl,--build-id=none -Wl,--no-warn-rwx-segments"

rm -f ./*.app ./*.elf ./*.bin ./*.o

step() { printf '\r  🔨 %-13s [%d/4] %-8s' "$APP_NAME" "$1" "$2"; }
trap 'printf "\r  ❌ %-13s build failed            \n" "$APP_NAME"' ERR

step 1 leaves
python3 ./gen_leaves.py badapple.ba "$((LEAF_WIN_SIZE))" badapple_stream.h "${APP}_assets.bin" >/dev/null

step 2 compile
"$CC" $CFLAGS $LDFLAGS "${APP}_app.c" -lgcc -o "${APP}.elf"
if grep -Eq 'libgcc\.a\(_(u)?divsi3\.o\)' "${APP}.map"; then
    printf 'Bad Apple linked a libgcc division routine\n'; exit 1
fi

step 3 objcopy
"$OBJCOPY" -O binary -j .app "${APP}.elf" "${APP}.bin"

step 4 pack
LEAVES=()
for leaf in leaf[0-9][0-9].bin; do LEAVES+=(--leaf "$leaf"); done
python3 ../pack_app.py "${APP}.bin" "${OUT}.app" \
    --name "$APP_NAME" --ver "$APP_VER" --api-min "$APP_API_MIN" \
    --vma "${APP_VMA}" --win-size "$LEAF_WIN_SIZE" "${LEAVES[@]}" \
    --assets "${APP}_assets.bin" >/dev/null
trap - ERR

# Its size class, root and largest leaf (app_report.sh).
. ../app_report.sh
app_report "$APP_NAME" "${OUT}.app" "${APP}.bin"
