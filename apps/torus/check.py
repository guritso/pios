"""Run the release ELF under ARM PiOS; optionally compare the old VUIF pixels."""

import os
import struct
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP, UC_CPU_ARM_926,
)

from arm import Vita

PACKAGE = Path("build/torus.elf")
MAP = Path("build/torus/torus.map")
FRAME_BYTES = 40960


class Legacy:
    """Run the project's unchanged resident-raster ARM test fixture."""

    def __init__(self, reference):
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_926)
        for p, size in ((0x14000000, 0x20000), (0x14040000, 0x10000),
                        (0x14200000, 0x10000), (0x14280000, 0x1000)):
            uc.mem_map(p, size)
        uc.mem_write(0x14000000, (reference / "harness.bin").read_bytes())
        uc.mem_write(0x14040000, (reference / "old.bin").read_bytes())

    def draw(self, ms, key):
        uc = self.uc
        head = struct.pack("<4I16s16s16s", 1, ms, 0, 0, key, b"", b"")
        out = 0x14200004
        uc.mem_write(out, head + bytes(FRAME_BYTES))
        for reg, val in ((UC_ARM_REG_R0, 0x14040000), (UC_ARM_REG_R1, out),
                         (UC_ARM_REG_SP, 0x14281000), (UC_ARM_REG_LR, 0x14010000)):
            uc.reg_write(reg, val)
        uc.emu_start(0x14000000, 0x14010000, count=4_000_000)
        assert uc.reg_read(UC_ARM_REG_PC) == 0x14010000
        assert uc.reg_read(UC_ARM_REG_R0) in (1, 2)
        return bytes(uc.mem_read(out + len(head), FRAME_BYTES))


def run(folder, reference):
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   capture_output=True, check=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("torus.elf", PACKAGE.read_bytes())
    v = Vita(card, auto_tmp=True, build=os.getenv("PIOS_TORUS_KERNEL", "build-pan-test"), block_clock=True)
    now, consumed = 0, 0
    events, parity, frames = [], [], []
    legacy = Legacy(reference) if reference else None
    draw_line = next(line for line in MAP.read_text().splitlines() if line.rstrip().endswith(" draw"))
    address = int(draw_line.split()[0], 16)

    def user_read(cpu, addr, size):
        def word(address):
            return int.from_bytes(cpu.mem_read(address, 4), "little")
        ttb = word(v.addr["kernel_ttb"])
        out = bytearray()
        while size:
            assert 0x00400000 <= addr < 0x00500000
            l2 = word(ttb + (addr >> 20) * 4)
            assert (l2 & 3) == 1
            pte = word((l2 & ~1023) + ((addr >> 12) & 255) * 4)
            assert (pte & 3) == 2
            offset = addr & 4095
            take = min(size, 4096 - offset)
            out.extend(cpu.mem_read((pte & ~4095) + offset, take))
            addr += take
            size -= take
        return out

    def observe(cpu, pc, size, data):
        ptr = cpu.reg_read(UC_ARM_REG_R0)
        surface = struct.unpack("<10I", user_read(cpu, ptr, 40))
        key = bytes(user_read(cpu, surface[2], 9)).split(b"\0")[0]
        assert surface[6] == 160 and surface[8] == 128
        events.append((surface[9], key))

    def read(sym):
        return int.from_bytes(v.cpu.mem_read(v.addr[sym], 4), "little")

    def local(cmd):
        v.cpu.mem_write(v.buffer, cmd.encode() + b"\0")
        v.call("shell_service", 0, v.buffer, v.buffer + 256)
        return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0", 1)[0].decode()

    def step(n, *keys):
        nonlocal now, consumed
        v.events.extend(keys)
        for _ in range(n):
            now += 10
            before = v.frames
            v.call("schedule", now)
            if legacy:
                for ms, key in events[consumed:]:
                    parity.append(legacy.draw(ms, key))
                consumed = len(events)
            if v.frames > before and read("fb_owner") and events:
                displayed = bytes(v.display_pixels())
                if not any(displayed):  # /dev/fb0 initially clears before the first draw finishes.
                    continue
                if legacy:
                    assert displayed in parity[-3:], (now, events[-3:])
                frames.append(displayed)

    try:
        v.cpu.hook_add(UC_HOOK_CODE, observe, None, address, address)
        before = len(events)
        local("DISPLAY=:0 /sd/torus.elf")
        step(120)
        assert read("fb_owner"), v.lines
        fast = len(events) - before
        assert fast >= 20 and len(set(frames)) >= 15, (fast, len(set(frames)), v.lines)
        before = len(events)
        step(105, ord("3"), -ord("3"))
        normal = len(events) - before
        assert 8 <= normal <= 14 and fast > normal, (fast, normal)
        step(16, ord("2"), -ord("2"))
        assert any(key == b"Tecla 50" for _, key in events)
        step(16, 0x133, -0x133)
        assert sum(key == b"Tecla 51" for _, key in events) == 2
        step(16, 9, -9)
        assert not read("fb_owner") and not read("input_owner")
        print(f"ARM Torus: {fast} fast callbacks / 1.2 guest seconds; {normal} normal / 1.05 seconds.")
        print("2/3 control edges, exit, " + (f"{len(frames)} frames match the original VUIF." if legacy else "real changing frames."))
    finally:
        v.close()


with tempfile.TemporaryDirectory() as folder:
    ref = os.getenv("PIOS_LEGACY_TORUS_REFERENCE")
    run(Path(folder), Path(ref) if ref else None)
