#!/bin/sh
# Requires dosfstools. All media are newly created regular images.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc=${CC:-clang}
"$cc" -DPIOS_TEST_DMA -I. -Iinclude -std=c11 -O1 -g -Wall -Wextra -Werror \
    -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    tests/swap_store.c kernel/swap.c fs/block.c fs/vfs.c tools/media.c \
    vendor/fatfs/ff.c vendor/fatfs/ffunicode.c \
    -Wl,--gc-sections -Wl,--wrap=media_write -Wl,--wrap=media_read -Wl,--wrap=media_open -o "$tmp/test"
PIOS_SD_IMAGE="$tmp/no-card.img" "$tmp/test" ram
for test in async ok collision full sd; do
    mkfs.fat -C -F 16 "$tmp/$test.img" 16384 >/dev/null
    PIOS_SD_IMAGE="$tmp/$test.img" "$tmp/test" "$test"
    fsck.fat -n "$tmp/$test.img" >/dev/null
done
for fmt in 12 32; do
    size=1440
    test "$fmt" = 12 || size=65536
    img="$tmp/fat$fmt.img"
    mkfs.fat -C -F "$fmt" "$img" "$size" >/dev/null
    PIOS_SD_IMAGE="$img" "$tmp/test" async
    PIOS_SD_IMAGE="$img" "$tmp/test" sd
    fsck.fat -n "$img" >/dev/null
done
for test in dirty harderror mismatch; do
    mkfs.fat -C -F 16 "$tmp/$test.img" 16384 >/dev/null
    python3 - "$tmp/$test.img" "$test" <<'PY'
import struct,sys
with open(sys.argv[1],'r+b') as f:
    b=f.read(512)
    start=struct.unpack_from('<H',b,14)[0]*512
    length=struct.unpack_from('<H',b,22)[0]*512
    if sys.argv[2] in ('dirty','harderror'):
        for at in (start+3,start+length+3):
            f.seek(at);f.write(b'\x7f' if sys.argv[2]=='dirty' else b'\xbf')
    else:
        f.seek(start+length+16);f.write(b'\x12')
PY
    before=$(sha256sum "$tmp/$test.img")
    case "$test" in
        dirty) diagnostic=dirty;;
        harderror) diagnostic='I/O flag';;
        mismatch) diagnostic='copies differ';;
    esac
    PIOS_SD_IMAGE="$tmp/$test.img" "$tmp/test" "$diagnostic"
    test "$before" = "$(sha256sum "$tmp/$test.img")"
done
for test in new existing; do
    img="$tmp/late-$test.img"
    mkfs.fat -C -F 16 "$img" 16384 >/dev/null
    PIOS_SD_IMAGE="$img" "$tmp/test" "prepare-$test"
    # Copy 0 remains untouched. Corrupt just entry 256 in copy 1; start
    # hashing beyond the FAT16 root directory (the cluster data area).
    first_data=$(python3 - "$img" <<'PY'
import struct,sys
with open(sys.argv[1],'r+b') as f:
    b=f.read(512)
    start=struct.unpack_from('<H',b,14)[0]
    length=struct.unpack_from('<H',b,22)[0]
    root=struct.unpack_from('<H',b,17)[0]
    f.seek((start+length+1)*512)
    old=f.read(2)
    f.seek(-2,1)
    f.write(b'\xff\xff' if old != b'\xff\xff' else b'\x00\x00')
    print(start+b[16]*length+(root*32+511)//512)
PY
    )
    before=$(dd if="$img" bs=512 skip="$first_data" status=none | sha256sum)
    PIOS_SD_IMAGE="$img" "$tmp/test" "reject-$test"
    test "$before" = "$(dd if="$img" bs=512 skip="$first_data" status=none | sha256sum)"
done

mkfs.fat -C -F 32 "$tmp/mirror.img" 65536 >/dev/null
PIOS_SD_IMAGE="$tmp/mirror.img" "$tmp/test" mirror
