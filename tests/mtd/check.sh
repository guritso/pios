#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -I. drivers/mtd/nv.c tests/mtd/check.c -o "$tmp/check"
"$tmp/check"
cc -std=c11 -I. -Ivendor/fatfs drivers/mtd/nv.c tests/mtd/mount.c \
    vendor/fatfs/ff.c vendor/fatfs/ffunicode.c -o "$tmp/mount"
"$tmp/mount"
