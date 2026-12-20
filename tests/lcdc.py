"""ARM display path with synthetic LCDC registers and completion latch."""
import sys
from pathlib import Path
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from arm import Vita

v = Vita(build='build')
c = v.cpu
base = 0x20d00000
c.mem_map(base, 4096)
c.mem_map(0x81003000, 4096)
c.mem_map(0x20500000, 8192)
cleaned = []
def clean(cpu, addr, size, data):
    cleaned.append(addr)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

pc = v.addr['clean_dcache']
c.hook_add(UC_HOOK_CODE, clean, None, pc, pc)
v.put(v.addr['platform'], 0)

def submit(text):
    c.mem_write(v.buffer, text + b'\0')
    v.call('output', v.buffer)
    v.call('refresh')

def word(offset):
    return int.from_bytes(c.mem_read(base + offset, 4), 'little')

submit(b'first frame')
assert word(0) & 8 and word(0x110) & 1
addr = word(0x24) << 2
assert addr == v.addr['pixels'] and addr % 32 == 0
first = c.mem_read(addr, 40960)
submit(b'second frame')
assert c.mem_read(addr, 40960) == first and len(cleaned) == 1
v.put(base + 0x11c, 1)
v.call('refresh')
assert word(0x114) == 1 and len(cleaned) == 2
second = word(0x24) << 2
assert second == v.addr['scan_pixels'] and second != addr
assert c.mem_read(addr, 40960) == first
assert c.mem_read(second, 40960) != first
# Model write-one-to-clear, which Unicorn's mapped RAM cannot do.
v.put(base + 0x11c, 0)
submit(b'third frame')
assert word(0x24) << 2 == second and len(cleaned) == 2
v.put(base + 0x11c, 1)
v.call('refresh')
assert word(0x24) << 2 == addr and len(cleaned) == 3
v.close()
print('ARM LCDC submission, in-flight protection and completion OK')
