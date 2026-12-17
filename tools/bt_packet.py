"""Build a private controller test packet from the verified VITA IV backup."""

from bluetooth_probe import emulate, require
from unicorn.arm_const import UC_ARM_REG_SP


def board_config(rom, init):
    # Run only the byte packing part of the original routine. Use NV defaults
    # for the optional calibration override and the observed SMC revision 609.
    cpu = emulate(rom[:0x40000], 0)
    stack = 0x100000
    cpu.mem_map(stack, 4096)
    cpu.reg_write(UC_ARM_REG_SP, stack)
    cpu.mem_map(0x042B1000, 0x10000)
    cpu.mem_write(0x042B1844, init)
    for first, second, tag, dest in [
        (0x3AE880, 0x3BE888, bytes.fromhex("91010800"), 0x22C),
        (0x3AE9A4, 0x3BE9AC, bytes.fromhex("ba010c01"), 0x120),
    ]:
        size = 4 + int.from_bytes(tag[2:], "little")
        record = rom[first : first + size]
        require(
            record[:4] == tag and record == rom[second : second + size], "NV mismatch"
        )
        cpu.mem_write(stack + dest, record[4:])
    cpu.emu_start(0x37F7B, 0x3830A, count=4096)
    cpu.emu_start(0x38337, 0x3837E, count=256)
    return bytes(cpu.mem_read(stack + 4, 0x110))
