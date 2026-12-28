"""Reject resident code that the RAM loader would omit."""

import subprocess
import sys
from pathlib import Path


def check(image, elf):
    start = 0x14000000
    stop = start + image.stat().st_size
    symbols = subprocess.check_output(["llvm-nm", "--defined-only", elf], text=True)
    found = False
    for line in symbols.splitlines():
        fields = line.split(maxsplit=2)
        if len(fields) != 3 or fields[1] not in ("T", "t"):
            continue
        address, _, symbol = fields
        if not start <= int(address, 16) < stop:
            raise SystemExit(f"{symbol} at {address} outside {image}")
        found |= symbol == "_start" and int(address, 16) == start
    if not found:
        raise SystemExit(f"Missing RAM entry point for {image}")


def check_nor_size(nbytes):
    # Share the signer's A/B wire layout (including its three marker pages).
    # This build-only check needs neither a key nor a device.
    from boot_ab import END, START
    cap = END - START
    if not 0 < nbytes <= cap:
        raise SystemExit(f"NOR payload {nbytes} bytes outside signed slot budget 1..{cap}")
    return cap - nbytes


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--nor"):
        raise SystemExit("usage: check_ram.py IMAGE ELF [--nor]")
    image = Path(sys.argv[1])
    check(image, Path(sys.argv[2]))
    if len(sys.argv) == 4:
        n = image.stat().st_size
        print(f"NOR A/B payload {n} bytes; {check_nor_size(n)} bytes spare")
