#!/usr/bin/env bash
# AirCopy paged overlay. Armel owns compilation and hardware validation.
set -euo pipefail

APP="$(basename "$PWD")"
APP_NAME="AirCopy"
APP_VER="0.3"
APP_API_MIN=5
APP_VMA=${APP_VMA:-0x20000280}
LEAF_WIN_SIZE=0x0900                 # balanced root and largest protocol leaf
LEAF_NAMES="UI AIR-RX-HASH AIR-RX-DATA AIR-TX K-PLUG-RX-HASH K-PLUG-RX-DATA K-PLUG-TX FLASH-2M-RX FLASH-2M-TX"

CC=/opt/toolchain/bin/arm-none-eabi-gcc
OBJCOPY=/opt/toolchain/bin/arm-none-eabi-objcopy
command -v arm-none-eabi-gcc >/dev/null 2>&1 && { CC=arm-none-eabi-gcc; OBJCOPY=arm-none-eabi-objcopy; }

CFLAGS="-mcpu=cortex-m0plus -mthumb -Os -fno-jump-tables -fno-tree-loop-distribute-patterns \
  -std=gnu11 -ffreestanding -fno-builtin -fno-common -fomit-frame-pointer \
  -ffunction-sections -fdata-sections -Wall -Wextra"
LDFLAGS="-nostdlib -nostartfiles -T app.ld -Wl,--defsym,APP_VMA=${APP_VMA} \
  -Wl,--defsym,LEAF_WIN_SIZE=${LEAF_WIN_SIZE} -Wl,--gc-sections \
  -Wl,-Map=${APP}.map -Wl,--build-id=none -Wl,--no-warn-rwx-segments"

rm -f ./*.app ./*.elf ./*.bin ./*.o
step() { printf '\r  🔨 %-13s [%d/5] %-8s' "$APP_NAME" "$1" "$2"; }
trap 'printf "\r  ❌ %-13s build failed            \n" "$APP_NAME"' ERR

step 1 assets
python3 ./gen_assets.py aircopy_assets.bin aircopy_assets.h

step 2 compile
"$CC" $CFLAGS -c aircopy_app.c -o aircopy_root.o
"$CC" $CFLAGS -c ui.c -o aircopy_ui.o
"$CC" $CFLAGS -DAC_VARIANT=0 -DAC_TRANSFER_ROLE=0 -DAC_RX_PHASE=1 -c transfer.c -o transfer_air_rx_hash.o
"$CC" $CFLAGS -DAC_VARIANT=0 -DAC_TRANSFER_ROLE=0 -DAC_RX_PHASE=2 -c transfer.c -o transfer_air_rx_data.o
"$CC" $CFLAGS -DAC_VARIANT=0 -DAC_TRANSFER_ROLE=1 -c transfer.c -o transfer_air_tx.o
"$CC" $CFLAGS -DAC_VARIANT=1 -DAC_TRANSFER_ROLE=0 -DAC_RX_PHASE=1 -c transfer.c -o transfer_cable_rx_hash.o
"$CC" $CFLAGS -DAC_VARIANT=1 -DAC_TRANSFER_ROLE=0 -DAC_RX_PHASE=2 -c transfer.c -o transfer_cable_rx_data.o
"$CC" $CFLAGS -DAC_VARIANT=1 -DAC_TRANSFER_ROLE=1 -c transfer.c -o transfer_cable_tx.o
"$CC" $CFLAGS -DAC_VARIANT=2 -DAC_TRANSFER_ROLE=0 -c transfer.c -o transfer_flash_rx.o
"$CC" $CFLAGS -DAC_VARIANT=2 -DAC_TRANSFER_ROLE=1 -c transfer.c -o transfer_flash_tx.o

step 3 link
"$CC" $CFLAGS $LDFLAGS aircopy_root.o aircopy_ui.o transfer_air_rx_hash.o \
  transfer_air_rx_data.o transfer_air_tx.o transfer_cable_rx_hash.o \
  transfer_cable_rx_data.o transfer_cable_tx.o transfer_flash_rx.o \
  transfer_flash_tx.o -lgcc -o aircopy.elf
if grep -Eq 'libgcc\.a\(_(u)?divsi3\.o\)' aircopy.map; then
  printf 'AirCopy linked a division routine instead of the resident service\n'
  exit 1
fi

step 4 objcopy
"$OBJCOPY" -O binary -j .app aircopy.elf aircopy.bin
"$OBJCOPY" -O binary -j .leaf0 aircopy.elf aircopy_ui.bin
"$OBJCOPY" -O binary -j .leaf1 aircopy.elf transfer_air_rx_hash.bin
"$OBJCOPY" -O binary -j .leaf2 aircopy.elf transfer_air_rx_data.bin
"$OBJCOPY" -O binary -j .leaf3 aircopy.elf transfer_air_tx.bin
"$OBJCOPY" -O binary -j .leaf4 aircopy.elf transfer_cable_rx_hash.bin
"$OBJCOPY" -O binary -j .leaf5 aircopy.elf transfer_cable_rx_data.bin
"$OBJCOPY" -O binary -j .leaf6 aircopy.elf transfer_cable_tx.bin
"$OBJCOPY" -O binary -j .leaf7 aircopy.elf transfer_flash_rx.bin
"$OBJCOPY" -O binary -j .leaf8 aircopy.elf transfer_flash_tx.bin

step 5 pack
python3 ../pack_app.py aircopy.bin AirCopy.app --name "$APP_NAME" --ver "$APP_VER" \
  --api-min "$APP_API_MIN" --vma "$APP_VMA" --win-size "$LEAF_WIN_SIZE" \
  --require beam2 --require serial --require flashrw --leaf aircopy_ui.bin \
  --leaf transfer_air_rx_hash.bin --leaf transfer_air_rx_data.bin \
  --leaf transfer_air_tx.bin --leaf transfer_cable_rx_hash.bin \
  --leaf transfer_cable_rx_data.bin --leaf transfer_cable_tx.bin \
  --leaf transfer_flash_rx.bin --leaf transfer_flash_tx.bin \
  --assets aircopy_assets.bin >/dev/null
trap - ERR

. ../app_report.sh
app_report "$APP_NAME" AirCopy.app aircopy.bin
