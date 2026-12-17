#!/bin/sh
# Run from repository root. Only temporary objects, synthetic MMIO, no card.
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
clang --target=arm-none-eabi -march=armv5te -mthumb -ffreestanding -Os -std=c11 \
    -I. -isystem vendor/fpdoom/fpdoom -Wall -Wextra -Werror \
    -DPI_SD_READ_DMA=1 -DPI_SD_WRITE_TRIAL=1 \
    -nostdlib -fuse-ld=lld -Wl,-T,tests/mmc/test.ld tests/mmc/driver.c -o "$work/test.elf"
llvm-objcopy -O binary -j .image "$work/test.elf" "$work/test.bin"
uv run --no-project --with unicorn python -B tests/mmc/arm.py "$work/test.bin"
