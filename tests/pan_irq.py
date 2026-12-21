"""Exercise the ARM mailbox with synthetic SC6531E interrupts."""
import subprocess
import sys
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_SP

build = Path(sys.argv[1] if len(sys.argv) > 1 else "build-pan")
table = subprocess.check_output(["llvm-nm", "--defined-only", build / "arm/pios.elf"], text=True)
symbols = {name: int(addr, 16) for addr, _, name in (line.split(maxsplit=2) for line in table.splitlines())}
cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
base = 0x14000000
cpu.mem_map(base, 4 << 20)
cpu.mem_write(base, (build / "pios.bin").read_bytes())
for addr in (0x30100000, 0x80000000, 0x81000000, 0x8b000000):
    cpu.mem_map(addr, 4096)

def put(addr, n):
    cpu.mem_write(addr, n.to_bytes(4, "little"))

def get(addr):
    return int.from_bytes(cpu.mem_read(addr, 4), "little")

def call(name, *args):
    stop = base + 0x300000
    for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), args):
        cpu.reg_write(r, v)
    cpu.reg_write(UC_ARM_REG_SP, stop - 16)
    cpu.reg_write(UC_ARM_REG_LR, stop | 1)
    cpu.emu_start(symbols[name] | 1, stop, count=50000)
    assert cpu.reg_read(UC_ARM_REG_PC) == stop
    return cpu.reg_read(UC_ARM_REG_R0)

events = []
def callback(cpu, pc, size, data):
    ptr = cpu.reg_read(UC_ARM_REG_R1)
    events.append(bytes(cpu.mem_read(ptr, cpu.reg_read(UC_ARM_REG_R2))))
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

cb = base + 0x210000
cpu.hook_add(UC_HOOK_CODE, callback, None, cb, cb)
put(symbols["receive_packet"], cb | 1)
put(symbols["armed"], 1)
put(symbols["platform"], 1)
ptr = base + 0x200000
cpu.mem_write(ptr, b"abc")
assert call("send_packet", 2, ptr, 3) == 0
put(symbols["uptime_ms"], 500)
call("mailbox")
assert not events and call("send_packet", 1, ptr, 2) != 0
assert cpu.mem_read(0x30100400, 4) == b"\x02abc"
put(symbols["rx_count"], 8)
put(0x301003f8, 3)
cpu.mem_write(0x301005f4, b"\x04\x10\x00")
put(0x80000000, 3 << 29)
call("pan_rx_capture")
put(0x80000000, 0)
assert get(0x301003f8) == 3 and get(symbols["rx_pending"])
assert not events
put(symbols["rx_count"], 0)
call("mailbox")
assert get(0x301003f8) == 0 and len(events) == 2, events
assert events[0] == b"\x10\x00"
call("mailbox")
assert len(events) == 2 and call("send_packet", 1, ptr, 2) == 0
print("ARM mailbox ownership, concurrent IRQ29/30, backpressure and deferred callbacks passed")
