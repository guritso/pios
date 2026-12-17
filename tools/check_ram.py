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


if __name__ == "__main__":
    check(Path(sys.argv[1]), Path(sys.argv[2]))
