#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
kernel=${PIOS_ARM_BUILD:-build}
mode=${1:-small}
mkdir -p build/lazy-ro-tests
export TMPDIR="$PWD/build/lazy-ro-tests"
export PIOS_LAZY_PROBES="$TMPDIR"
for name in probe small; do
    clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te \
        -ffreestanding -nostdlib -fno-pie -fno-stack-protector -Iinclude -Iusr \
        -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,-n \
        -Wl,--strip-all -Wl,--gc-sections "tests/lazy_ro/$name.c" \
        "tests/lazy_ro/$name.S" "usr/user_rt.c" -o "$TMPDIR/$name.elf"
done
uv run --offline --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' \
    python -B tests/lazy_ro/prove.py "$kernel" "$mode"
