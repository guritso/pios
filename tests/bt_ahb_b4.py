"""Run the PAN boot register update against synthetic SC6531E MMIO."""
from pathlib import Path
import struct
import sys

from unicorn import UC_HOOK_MEM_WRITE

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita

v = Vita(build="build")
base = 0x20500000
b4 = base + 0xb4
if not any(lo <= base <= hi for lo, hi, _ in v.cpu.mem_regions()):
    v.cpu.mem_map(base, 4096)
writes = []


def record(cpu, access, addr, size, value, user):
    writes.append((addr, size, value))


v.cpu.hook_add(UC_HOOK_MEM_WRITE, record, None, base, base + 4095)
for seed in (0, 0x08080808, 0x38080808, 0x1888a823, 0xffffffff):
    v.put(b4, seed)
    writes.clear()
    v.call("vita_ahb_init")
    expected = seed | 0x30000000
    assert writes == [(b4, 4, expected)], (seed, writes)
    assert v.cpu.mem_read(b4, 4) == struct.pack("<I", expected)
print("ARM: only AHB +0xb4 written, bits 28/29 set, other fields preserved")
