"""Run the release ELF under ARM PiOS; optionally compare the old VUIF scene."""

import os
import re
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

PACKAGE = Path(os.getenv("PIOS_TORUS_ELF", "build/torus.elf"))
MAP = Path(os.getenv("PIOS_TORUS_MAP", "build/torus/torus.map"))
FRAME_BYTES = 40960
FONT = bytes.fromhex(" ".join(re.findall(r"0x([0-9a-f]{2}),", Path(
    "vendor/fpdoom/fpmenu/font8x16.h").read_text())))


def footer_startswith(frame, text):
    for i, char in enumerate(text):
        glyph = (ord(char) - 32) * 16
        for dy in range(16):
            for dx in range(8):
                # LCD pixels are stored rotated from the logical 160×128.
                x, y = 4 + i * 8 + dx, 111 + dy
                at = (x * 128 + 127 - y) * 2
                expected = b"\xf3\x94" if FONT[glyph + dy] & (0x80 >> dx) else b"\0\0"
                if frame[at:at + 2] != expected:
                    return False
    return True


def scene_without_rate(frame):
    frame = bytearray(frame)
    for x in range(4, 4 + 13 * 8):  # The separate Voltar label starts after the rate.
        frame[x * 256 + 2:x * 256 + 34] = bytes(32)
    return bytes(frame)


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
    events, parity, frames, metrics = [], [], [], []
    metrics_name = "display_status_read" if "display_status_read" in v.addr else "display_hud_apply"
    state_name = "display_stats" if metrics_name == "display_status_read" else "hud"
    metrics_stub = None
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

    def observe_metrics(cpu, pc, size, data):
        metrics.append(struct.unpack("<7I", cpu.mem_read(v.addr[state_name], 28)))
        if metrics_stub:
            # Model a distinctly different measured rate or ABI without
            # bypassing the real app's syscall and framebuffer path.
            ptr = cpu.reg_read(UC_ARM_REG_R0 if metrics_name == "display_status_read" else UC_ARM_REG_R1)
            cpu.mem_write(ptr, struct.pack("<7I", *metrics_stub))
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def read(sym):
        return int.from_bytes(v.cpu.mem_read(v.addr[sym], 4), "little")

    def local(cmd, tty=0):
        v.cpu.mem_write(v.buffer, cmd.encode() + b"\0")
        v.call("shell_service", tty, v.buffer, v.buffer + 256)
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
                    parity.append(scene_without_rate(legacy.draw(ms, key)))
                consumed = len(events)
            if v.frames > before and read("fb_owner") and events:
                displayed = bytes(v.display_pixels())
                if not any(displayed):  # /dev/fb0 initially clears before the first draw finishes.
                    continue
                if legacy:
                    assert scene_without_rate(displayed) in parity[-3:], (now, events[-3:])
                frames.append(displayed)

    try:
        v.cpu.hook_add(UC_HOOK_CODE, observe, None, address, address)
        if metrics_name in v.addr and state_name in v.addr:
            address = v.addr[metrics_name] & ~1
            v.cpu.hook_add(UC_HOOK_CODE, observe_metrics, None, address, address)
        before = len(events)
        local("DISPLAY=:0 /sd/torus.elf")
        step(140)
        assert read("fb_owner"), v.lines
        fast = len(events) - before
        assert fast >= 20 and len(set(frames)) >= 15, (fast, len(set(frames)), v.lines)
        if metrics:
            assert len(metrics) <= 7, len(metrics)
            sampled_fps = {sample[3] for sample in metrics if sample[3]}
            assert sampled_fps, metrics
            assert any(footer_startswith(frame, "LCD --") for frame in frames)
            assert any(footer_startswith(frame, f"LCD {fps}F")
                       for fps in sampled_fps for frame in frames), sampled_fps
        else:
            assert any(footer_startswith(frame, "DRAW ") for frame in frames)
        old_kernel = os.getenv("PIOS_TORUS_OLD_KERNEL")
        if not old_kernel:
            # Halt presentation, not the app. A single pending slot is
            # allowed, then even longer than the ioctl timeout cannot make
            # the renderer spin or overwrite that unconsumed frame.
            assert local("stop lcd", tty=1).strip() == "OK"
            before = len(events)
            step(25)
            assert read("fb_owner") and len(events) <= before + 1, events[before:]
            assert local("start lcd", tty=1).strip() == "OK"
            before = len(events)
            step(10)
            assert len(events) > before, "presentation did not wake the app"

        before = len(events)
        step(105, ord("3"), -ord("3"))
        normal = len(events) - before
        assert 8 <= normal <= 14 and fast > normal, (fast, normal)
        step(16, ord("2"), -ord("2"))
        assert any(key == b"Tecla 50" for _, key in events)
        step(16, 0x133, -0x133)
        assert sum(key == b"Tecla 51" for _, key in events) == 2
        if not old_kernel:
            assert local("stop lcd", tty=1).strip() == "OK"
            step(2)
            before = len(events)
            step(8, 9, -9)
            assert len(events) == before, "exit key must not force another frame"
            assert local("start lcd", tty=1).strip() == "OK"
            print("ARM Torus: one pending frame, wake on slot release, and exit while LCD stalled.")
        else:
            step(16, 9, -9)
        assert not read("fb_owner") and not read("input_owner")
        print(f"ARM Torus: {fast} fast callbacks / 1.4 guest seconds; {normal} normal / 1.05 seconds.")
        print("2/3 control edges and exit; " + (f"{len(frames)} scenes match the original VUIF." if legacy else "real changing frames."))

        legacy = None
        if metrics:
            prior = len(frames)
            metrics_stub = (1, 2, 148, 37, 27, 0, 0)
            local("DISPLAY=:0 /sd/torus.elf")
            step(8)
            assert any(footer_startswith(frame, "LCD 37F") for frame in frames[prior:])
            step(8, 9, -9)
            assert not read("fb_owner")

            prior, checked = len(frames), len(metrics)
            metrics_stub = (99, 0, 0, 999, 0, 0, 0)
            local("DISPLAY=:0 /sd/torus.elf")
            step(8)
            assert len(metrics) == checked + 1, metrics[checked:]
            assert any(footer_startswith(frame, "DRAW --") for frame in frames[prior:])
            step(8, 9, -9)
            assert not read("fb_owner")
            metrics_stub = None

        prior, checked = len(frames), len(metrics)
        local("DISPLAY=:0 /sd/torus.elf --draw-fps")
        step(8)
        assert len(metrics) == checked
        assert any(footer_startswith(frame, "DRAW --") for frame in frames[prior:])
        step(8, 9, -9)
        assert not read("fb_owner")
        print("ARM Torus: LCD footer matches sampled completions; draw mode/fallback are labeled separately."
              if metrics else "ARM Torus: DRAW fallback and explicit draw mode work without completion statistics.")
    finally:
        v.close()


with tempfile.TemporaryDirectory() as folder:
    ref = os.getenv("PIOS_LEGACY_TORUS_REFERENCE")
    run(Path(folder), Path(ref) if ref else None)
