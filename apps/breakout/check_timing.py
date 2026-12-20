"""Exercise the same ELF on new and previous production ARM display ABIs."""
import os
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS
from arm import Vita

ACCENT = ((91 >> 3) << 11) | ((236 >> 2) << 5) | (212 >> 3)


def run(build, current, legacy_elf):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        card = tmp / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                       capture_output=True, check=True)
        with PyFatFS(str(card)) as fs:
            fs.writebytes("break.elf", Path("build/breakout.elf").read_bytes())
            if legacy_elf:
                fs.writebytes("old.elf", Path(legacy_elf).read_bytes())
        v = Vita(card, auto_tmp=True, build=build, block_clock=True)
        try:
            now = 0

            def step(ticks=1, *keys):
                nonlocal now
                v.events.extend(keys)
                for _ in range(ticks):
                    now += 5
                    v.call("schedule", now)

            def read(name):
                return int.from_bytes(v.cpu.mem_read(v.addr[name], 4), "little")

            def launch(file, flags=""):
                command = f"DISPLAY=:0 /sd/{file}.elf {flags}"
                v.cpu.mem_write(v.buffer, command.encode() + b"\0")
                v.call("shell_service", 0, v.buffer, v.buffer + 256)
                step(16)
                assert read("fb_owner") and read("input_owner")

            def pixel(x, y):
                i = 2 * (128 * x + 127 - y)
                return int.from_bytes(v.display_pixels()[i:i+2], "little")

            def count(window=200):
                frames = v.frames
                for _ in range(window):
                    step()
                return v.frames - frames

            launch("break")
            assert all(pixel(125 + 6*i, 5) == ACCENT for i in range(5)), "not five active life markers"
            if current:
                assert read("immediate_frame")
            static = count(40)
            assert static == 0, static
            # The lone unmapped matrix code (0x2b) still has no gameplay action.
            step(4, 0x2b, -0x2b)
            assert read("fb_owner") and count(4) == 0
            step(16, 13, -13)
            live = count()
            if current:
                assert live > 30, live
                # Suspend foreground job without dropping the physical descriptors.
                pid = read("fb_owner")
                colors = v.display_pixels()
                assert v.call("proc_kill", pid, 19) == 0
                step(21)
                assert v.display_pixels() != colors and read("fb_owner") == pid
                assert count(16) <= 1
                assert v.call("proc_kill", pid, 18) == 0
                step(8)
                assert read("fb_owner") == pid and read("input_owner") == pid
                assert count(40) > 3
            else:
                assert 18 <= live <= 25, live
            step(22, 9, -9)
            assert not read("fb_owner") and not read("input_owner")
            if current:
                assert not read("immediate_frame")
                if legacy_elf:
                    launch("old", "--auto")
                    assert not read("immediate_frame")
                    step(30, 13, -13)
                    default = count()
                    assert default <= 25, default
                    step(22, 9, -9)
                    assert not read("fb_owner")
                    print(f"default /dev/fb0: {default} changed presentations over 1 guest second")
            print(f"{'new' if current else 'previous'} kernel: five lives, {live} changed presentations over 1 guest second, none while static")
        finally:
            v.close()


def production(path, current, legacy):
    with tempfile.TemporaryDirectory() as tmp:
        # Production artifacts use a flat ELF path; Vita uses arm/pios.elf.
        image = Path(tmp)
        (image / "arm").mkdir()
        (image / "arm/pios.elf").symlink_to((path / "pios.elf").resolve())
        (image / "pios.bin").symlink_to((path / "pios.bin").resolve())
        run(image, current, legacy)


production(Path(os.getenv("PIOS_PREVIOUS_KERNEL") or "build/hud-production"), False, None)
current = os.getenv("PIOS_CURRENT_KERNEL")
legacy = os.getenv("PIOS_LEGACY_BREAKOUT")
if current:
    production(Path(current), True, legacy)
else:
    run("build-pan-test", True, legacy)
