"""Exercise the public overlay ABI with real PiOS user processes on ARM."""

import os
import struct
import subprocess
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS

from arm import Vita


def run(card):
    v = Vita(card, auto_tmp=True, block_clock=True)
    snapshot = v.call("malloc", 40960)
    sessions = []
    now = 0

    def launch(line):
        v.cpu.mem_write(v.buffer, line.encode() + b"\0")
        pid = v.call("tty_session_exec", v.buffer, 0)
        assert 0 < pid < 0x80000000, (line, pid)
        # An allocated but not yet dispatched session starts with result
        # -1. Unallocated ids report 255. This avoids needing an address
        # for tty_session_lookup, which is usually inlined by ARM LTO.
        new = [tty for tty in range(2, 3 + len(sessions)) if tty not in sessions
               and v.call("tty_session_result", tty) == 0xffffffff]
        assert len(new) == 1, (line, pid, new)
        sessions.append(new[0])
        return new[0]

    def step():
        nonlocal now
        now += 20
        v.call("schedule", now)

    def until(predicate, label):
        for _ in range(150):
            if predicate():
                return
            step()
        raise AssertionError((label, now, v.lines[-6:]))

    def exit_ok(tty):
        rc = v.call("tty_session_result", tty)
        assert rc in (0xffffffff, 0), (tty, rc, now, v.lines[-6:])
        return rc == 0

    def capture():
        if v.call("display_capture", snapshot):
            return b""
        return bytes(v.cpu.mem_read(snapshot, 40960))

    def rectangle(x, y, expected):
        data = capture()
        if not data:
            return False
        start = (y * 160 + x) * 2
        return (struct.unpack_from("<3H", data, start) +
                struct.unpack_from("<3H", data, start + 320)) == expected

    colors = (0xf800, 0x07e0, 0x001f, 0xffff, 0xffe0, 0x07ff)
    solid = (0x1144,) * 6
    try:
        assert snapshot
        v.cpu.mem_write(v.buffer, b"ls /dev\0")
        v.call("shell_service", 0, v.buffer, v.buffer + 256)
        output = bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0", 1)[0]
        assert b"overlay0" in output.split(), output

        # Merely assigning a tty to a process must not admit it to the device.
        v.cpu.mem_write(v.buffer, b"/sd/overlay-probe\0")
        detached = v.call("proc_spawn_path", v.buffer, 2, 1, 0)
        assert 0 < detached < 0x80000000
        result = v.buffer + 128
        v.put(result, 0x12345678)
        until(lambda: v.call("proc_wait", detached, result) == detached, "unauthorized process")
        assert v.cpu.mem_read(result, 4) == b"\0" * 4

        launch("/sd/overlay-probe base")
        until(lambda: rectangle(8, 11, solid), "base framebuffer")

        owner = launch("/sd/overlay-probe exercise")
        until(lambda: rectangle(8, 11, colors), "valid frame after rejected writes")
        other = launch("/sd/overlay-probe busy")
        until(lambda: exit_ok(other), "exclusive overlay owner")

        until(lambda: rectangle(20, 11, colors), "moved overlay")
        assert rectangle(8, 11, solid), "vacated location must reveal the game"
        until(lambda: rectangle(20, 11, solid), "explicit hide")
        assert not exit_ok(owner), "hide must retain the open descriptor"
        until(lambda: rectangle(20, 11, colors), "redraw after hide")
        until(lambda: exit_ok(owner), "user-mode validation and exit")
        until(lambda: rectangle(20, 11, solid), "overlay cleared on process exit")

        replacement = launch("/sd/overlay-probe exec")
        until(lambda: exit_ok(replacement), "close-on-exec and reopen")
        demo = launch("DISPLAY=:0 /sd/overlay-demo")
        until(lambda: rectangle(5, 109, (0xf7df,) * 3 + (0x10a3,) * 3), "standalone badge")
        assert rectangle(8, 11, solid) and not exit_ok(demo)
        # Stop the owning session with current overlay contents still visible.
        v.call("tty_session_close", demo)
        sessions.remove(demo)
        until(lambda: rectangle(5, 109, solid), "session teardown removes badge")
        assert rectangle(8, 11, solid)
    finally:
        for tty in sessions:
            v.call("tty_session_close", tty)
        if snapshot:
            v.call("free", snapshot)
        v.close()


with tempfile.TemporaryDirectory() as folder:
    card = Path(folder) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True,
                   capture_output=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("overlay-probe", Path(os.getenv("PIOS_OVERLAY_PROBE", "build/overlay-probe.elf")).read_bytes())
        fs.writebytes("overlay-demo", Path(os.getenv("PIOS_OVERLAY_DEMO", "build/overlay-demo.elf")).read_bytes())
    run(card)
print("ARM /dev/overlay0: atomic packets, isolated ownership, exec cleanup, and standalone app OK")
