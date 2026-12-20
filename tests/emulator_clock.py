"""Compare native and Python IRQ injection at an exact ARM instruction boundary."""

import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, Uc
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_SPSR, UC_CPU_ARM_926)

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import USER_BASE, Vita
from arm_clock import NativeClock

IRQ = 0xFFFF0018
IRQ_STATUS = 0x8100000C


def run(native):
    arm = Vita.__new__(Vita)
    arm.irq_every, arm.user_steps = 13, 0
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_926)
    cpu.mem_map(USER_BASE, 4096)
    cpu.mem_map(IRQ_STATUS & ~0xfff, 4096)
    cpu.mem_map(IRQ & ~0xfff, 4096)
    # One Thumb NOP followed by a branch back, in isolated emulated RAM.
    cpu.mem_write(USER_BASE, b"\xc0\x46\xfd\xe7")
    cpu.reg_write(UC_ARM_REG_CPSR, 0x10)
    if native:
        clock = NativeClock(cpu, USER_BASE, USER_BASE + 4095)
        clock.state.every = arm.irq_every
    else:
        cpu.hook_add(UC_HOOK_CODE, arm.on_user, None, USER_BASE, USER_BASE + 4095)
    try:
        cpu.emu_start(USER_BASE | 1, IRQ, count=40)
        steps = clock.state.steps if native else arm.user_steps
        assert steps == arm.irq_every
        assert cpu.reg_read(UC_ARM_REG_PC) == IRQ
        assert bytes(cpu.mem_read(IRQ_STATUS, 4)) == b"\x05\0\0\0"
        return tuple(cpu.reg_read(reg) for reg in (UC_ARM_REG_CPSR, UC_ARM_REG_SPSR, UC_ARM_REG_LR))
    finally:
        if native:
            clock.close()


assert run(False) == run(True)
print("Native clock matches the exact Python IRQ boundary and register state")
