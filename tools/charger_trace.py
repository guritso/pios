"""Replay the stock trim selector offline, substituting only hardware calls."""
import argparse
import struct
from pathlib import Path

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R4,
                               UC_ARM_REG_R6, UC_ARM_REG_PC, UC_ARM_REG_LR,
                               UC_ARM_REG_SP)
from compare_battery import setup, call


def trace(root):
    cpu = setup(root)
    # setup() has pinned the physical capture. Map only chip ID and NV trim.
    ram = (root / 'dumps/stock-assert-20261223-153904/psram.bin').read_bytes()
    for addr, size in ((0x2b18c4, 4), (0x2f340a, 2)):
        cpu.mem_write(0x4000000 + addr, ram[addr:addr+size])
    target = 0x42b38e4
    observed = int.from_bytes(cpu.mem_read(target, 4), 'little')
    chip = call(cpu, 0xc4c, 0)
    fallback = int.from_bytes(cpu.mem_read(0x42f340a, 2), 'little')
    block = call(cpu, 0x2dcc6, 0x12)
    print(f'chip={chip:#x} block={block} NV={fallback} captured={observed}')
    if (chip, block, fallback, observed) != (0xa0002, 3, 34, 37):
        raise ValueError('unexpected stock profile')

    def hardware(c, pc, size, user):
        if pc == 0x9b8c:
            if c.reg_read(UC_ARM_REG_R0) != block:
                raise ValueError('unexpected eFuse selector')
            c.mem_write(c.reg_read(UC_ARM_REG_R1), struct.pack('<I', word))
        elif pc == 0x3fa0a:
            selected.append(c.reg_read(UC_ARM_REG_R0))
        c.reg_write(UC_ARM_REG_R0, 0)
        c.reg_write(UC_ARM_REG_PC, c.reg_read(UC_ARM_REG_LR))

    for addr in (0x2dd38, 0x9b8c, 0x3fa0a):
        cpu.hook_add(UC_HOOK_CODE, hardware, None, addr, addr)
    matches = []
    for word in [*range(64), 0x100, 0x125]:
        selected = []
        cpu.mem_write(target, bytes(4))
        cpu.reg_write(UC_ARM_REG_SP, 0x43ff000)
        cpu.reg_write(UC_ARM_REG_R4, 0x42f33e4)
        cpu.reg_write(UC_ARM_REG_R6, 0)
        cpu.emu_start(0x1fa41, 0x1fa78, count=1000)
        result = int.from_bytes(cpu.mem_read(target, 4), 'little')
        if selected != [result] or result != ((word & 63) or fallback):
            raise ValueError(f'selector failed for {word:#x}')
        if word < 64 and result == observed:
            matches.append(word)
    if matches != [observed]:
        raise ValueError('ambiguous trim')
    print('66 synthetic eFuse inputs passed. Matching low six bits:', matches)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    trace(parser.parse_args().stock)
