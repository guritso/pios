"""Inject a privileged data abort into the linked NOR kernel on ARM926."""
import runpy
import struct
import subprocess
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_SPSR, UC_ARM_REG_LR,
                               UC_ARM_REG_SP, UC_ARM_REG_R0, UC_ARM_REG_PC)

model = runpy.run_path("tests/vita_nor.py")
board = model["Board"](bytes(0x400000))
root = model["ROOT"]
ram = model["RAM"]
cpu = board.cpu
cpu.mem_write(ram, (root / "pios.bin").read_bytes())
rows = subprocess.check_output(["llvm-nm", root / "arm/pios.elf"], text=True)
sym = {f[2]: int(f[0], 16) for row in rows.splitlines() if len(f := row.split()) == 3}

def call(name, arg):
    done = ram + 0x310000
    cpu.reg_write(UC_ARM_REG_LR, done)
    cpu.reg_write(UC_ARM_REG_R0, arg)
    cpu.emu_start(sym[name] | 1, done, count=100000)
    assert cpu.reg_read(UC_ARM_REG_PC) == done
    return cpu.reg_read(UC_ARM_REG_R0)

sp = ram + 0x330000
cpu.reg_write(UC_ARM_REG_CPSR, 0xd3)
cpu.reg_write(UC_ARM_REG_SP, sp)
assert call("boot_watchdog", 1) == 0
assert board.word(0x82001048) == 14
board.writes.clear()
assert call("watchdog_refresh", 0) == 0
assert (0x82001044, 30) in board.writes and (0x82001040, 0) in board.writes
assert all(addr != 0x82001048 for addr, _ in board.writes)
cpu.mem_write(sym["recorder_armed"], model["pack"](1))
cpu.reg_write(UC_ARM_REG_LR, 0x14023456)
cpu.reg_write(UC_ARM_REG_CPSR, 0xd7)
cpu.reg_write(UC_ARM_REG_SPSR, 0xd3)
cpu.reg_write(UC_ARM_REG_LR, 0x14001238 + 8)
cpu.reg_write(UC_ARM_REG_R0, 0x1357)
cpu.emu_start(sym["trap_dabt_entry"], 0, count=30000)
addr = model["HANDOFF"] + 0x100
assert board.word(addr) == 0x43525331 and board.word(addr + 20) == 4
frame = struct.unpack("<20I", cpu.mem_read(addr + 32, 80))
assert frame[0] == 0x1357
assert frame[13:18] == (sp, 0x14023456, 0x14001238, 0xd3, 2), frame[13:18]
print("PASS ARM926 SVC data abort: r0, sp, lr, pc, cpsr, kind and runtime WDT reload")
