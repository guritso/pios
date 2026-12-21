#!/usr/bin/env bash
set -eu
src=../net/cm4
export TMPDIR="$PWD"
lw=../build-pan-src/lwip/src
clang=(clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -Oz -ffreestanding -fno-builtin -nostdlib)
cat "$src/worker.S" "$src/service.S" | sed 's/^\.text$/.section .text.entry,"ax",%progbits/' > cm4.S
"${clang[@]}" -fuse-ld=lld -ffunction-sections -fdata-sections \
    -I"$src" -I../net/pan -I"$lw/include" -idirafter ../vendor/fpdoom/newlib \
    -Wl,-T,"$src/worker.ld",--gc-sections,-n cm4.S "$src"/{sockets,control,stack,runtime}.c \
    "$lw"/core/{init,def,inet_chksum,ip,mem,memp,netif,pbuf,sys,tcp,tcp_in,tcp_out,timeouts,udp,dns}.c \
    "$lw"/core/ipv4/{icmp,ip4,ip4_addr,dhcp,acd,etharp}.c "$lw"/netif/ethernet.c -o worker.elf
llvm-objcopy -O binary worker.elf worker.bin
for part in rx publish; do
    "${clang[@]}" -c "$src/$part.S" -o "$part.o"
    llvm-objcopy -O binary -j .text "$part.o" "$part.bin"
done
python3 - <<'PY'
from pathlib import Path
import hashlib
for name, digest in [('rx','fe9598dd7393a3ba4747a466ff9ec213ec1743702be223625c73ea4f6ee2e2e1'),
                     ('publish','43b10f109d0cd0a5e23494dcfe9fa3028ae24271f9010f4f8a315eb1e9ee9e32'),
                     ('worker',None)]:
    b=Path(name+'.bin').read_bytes()
    if digest and hashlib.sha256(b).hexdigest()!=digest:
        raise SystemExit(name+' hook mismatch')
    Path(name+'.inc').write_text(','.join(map(str,b))+'\n')
PY
touch cm4.stamp
