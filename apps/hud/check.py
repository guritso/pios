"""Drive the userspace HUD, overlay demo and game in separate real ARM shells."""

import os
import re
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

from arm import Vita


def verify(card):
    build = os.getenv("PIOS_HUD_TEST_BUILD", os.getenv("PIOS_ARM_BUILD", "build-pan-test"))
    v = Vita(card, auto_tmp=True, build=build, block_clock=True)
    tick = 0
    sessions = []
    shot = v.call("malloc", 40960)

    def step():
        nonlocal tick
        tick += 20
        v.call("schedule", tick)

    def until(predicate, label):
        for _ in range(260):
            if predicate():
                return
            step()
        raise AssertionError((label, tick, v.lines[-5:]))

    def command(text, tty=0):
        v.cpu.mem_write(v.buffer, text.encode() + b"\0")
        v.call("shell_service", tty, v.buffer, v.buffer + 256)
        return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0", 1)[0].decode()

    def shell():
        sid = v.call("tty_session_exec", 0, 0)
        assert 0 < sid < 0x80000000
        # Inlined lookup would not appear in the production ELF. New
        # undispatched sessions have result -1; nonexistent ones have 255.
        new = [tty for tty in range(2, 3 + len(sessions)) if tty not in sessions
               and v.call("tty_session_result", tty) == 0xffffffff]
        assert len(new) == 1, new
        sessions.append(new[0])
        return new[0]

    def close(tty):
        v.call("tty_session_close", tty)
        sessions.remove(tty)

    def read(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name], 4), "little")

    def shown():
        p = v.overlay_plane
        return p is not None and p[2:4] == (19, 56)  # physical dimensions, rotated

    def stop_from_local(options="off"):
        command("/sd/hud.elf " + options)
        until(lambda: read("overlay_owner") == 0 and v.overlay_plane is None, options)
        # Allow the controller's CLI process to finish its bounded wait too.
        for _ in range(5):
            step()

    try:
        assert shot
        text = command("/sd/hud.elf status")
        assert text.startswith("HUD off") and "completed" in text, text

        hud_tty = shell()
        command("/sd/hud.elf on &", hud_tty)
        until(lambda: read("overlay_owner") != 0, "HUD owns overlay")
        hud_pid = read("overlay_owner")
        assert v.overlay_plane is None
        text = command("/sd/hud.elf status")
        assert text.startswith("HUD on (visible in graphics apps)"), text

        game_tty = shell()
        command("DISPLAY=:0 /sd/break.elf --auto &", game_tty)
        until(lambda: read("fb_owner") and shown(), "HUD over active game")
        game_pid = read("fb_owner")
        assert read("overlay_owner") == hud_pid != game_pid
        assert read("input_owner") == game_pid
        assert v.call("display_capture", shot) == 0
        x, y, w, h, plane = v.overlay_plane
        assert (x, y, w, h) == (107, 102, 19, 56)
        assert v.cpu.mem_read(shot + 2 * (160 * 2 + 102), 2) == b"\x63\x08"
        assert array_color(plane, 0x77fa) and array_color(plane, 0xffff)
        for _ in range(60):
            step()
        text = command("/sd/hud.elf status")
        assert text.startswith("HUD on") and "RAM " in text and "completed" in text, text
        assert re.search(r"[1-9][0-9]* FPS", text), text
        assert "app CPU" not in text  # No invented native CPU time in the emulator.

        stop_from_local()
        assert read("fb_owner") == game_pid and read("input_owner") == game_pid
        assert command("/sd/hud.elf status").startswith("HUD off")

        demo_tty = shell()
        command("DISPLAY=:0 /sd/overlay-demo &", demo_tty)
        until(lambda: read("overlay_owner") and v.overlay_plane is not None, "non-HUD overlay")
        demo_pid = read("overlay_owner")
        assert not shown() and demo_pid != hud_pid
        text = command("/sd/hud.elf off")
        assert "not owned by HUD" in text, text
        assert read("overlay_owner") == demo_pid, "hud off disturbed another app"
        assert "in use by another app" in command("/sd/hud.elf on")
        assert read("overlay_owner") == demo_pid
        text = command("/sd/hud.elf status")
        assert text.startswith("HUD off (overlay occupied by another app)"), text
        close(demo_tty)
        until(lambda: read("overlay_owner") == 0 and v.overlay_plane is None, "demo teardown")

        command("/sd/hud.elf toggle &", hud_tty)
        until(lambda: read("overlay_owner") and shown(), "toggle enables HUD")
        paused = read("overlay_owner")
        assert v.call("proc_kill", paused, 19) == 0  # SIGSTOP
        until(lambda: v.overlay_plane is None, "paused HUD hides")
        assert read("overlay_owner") == paused
        stop_from_local("toggle")
        command("/sd/hud.elf on &", hud_tty)
        until(lambda: read("overlay_owner") and shown(), "HUD restarted")
        close(hud_tty)
        until(lambda: read("overlay_owner") == 0 and v.overlay_plane is None, "HUD session teardown")
        assert read("fb_owner") == game_pid and read("input_owner") == game_pid
    finally:
        for tty in sessions:
            v.call("tty_session_close", tty)
        if shot:
            v.call("free", shot)
        v.close()


def array_color(data, color):
    return any(int.from_bytes(data[i:i + 2], "little") == color for i in range(0, len(data), 2))


with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True,
                   capture_output=True)
    with PyFatFS(str(card)) as fs:
        for name, env, default in (
            ("hud.elf", "PIOS_HUD_TEST_ELF", "build/hud.elf"),
            ("break.elf", "PIOS_HUD_TEST_BREAKOUT", "build/breakout.elf"),
            ("overlay-demo", "PIOS_OVERLAY_DEMO", "build/overlay-demo.elf"),
        ):
            fs.writebytes(name, Path(os.getenv(env, default)).read_bytes())
    verify(card)
print("ARM HUD package: telemetry, overlay + game, status/off/toggle, ownership and shell teardown OK")
