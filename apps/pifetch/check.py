"""Run the packaged program on the actual PiOS ARM kernel and a temporary FAT."""
import re
import subprocess
import tempfile
from pathlib import Path

from arm import Vita
from pyfatfs.PyFatFS import PyFatFS


def check(v):
    mem = v.call("malloc", 2304)
    assert mem
    now = 3723000
    tty = 2

    def step():
        nonlocal now
        now += 5
        v.call("schedule", now)
        v.call("proc_run")

    def run(args=""):
        cmd = ("/sd/pifetch.elf" + (" " + args if args else "")).encode()
        v.cpu.mem_write(mem, cmd + b"\0")
        peer = mem + 256
        pid = v.call("tty_session_exec", mem, peer)
        assert 0 < pid < 0x80000000, (cmd, pid)
        out, err = bytearray(), bytearray()
        try:
            for _ in range(1000):
                step()
                for idx, stream in ((1, out), (2, err)):
                    while True:
                        n = v.call("pipe_end_read", peer + 4 * idx, mem + 1024, 1024)
                        if n in (0, 0xfffffff5):
                            break
                        assert n <= 1024, (cmd, n)
                        stream.extend(v.cpu.mem_read(mem + 1024, n))
                        if n < 1024:
                            break
                status = v.call("tty_session_result", tty)
                if status != 0xffffffff:
                    return status, out.decode(), err.decode()
            raise AssertionError(("timed out", cmd, out, err))
        finally:
            for idx in range(3):
                v.call("pipe_end_close", peer + 4 * idx)
            v.call("tty_session_close", tty)

    try:
        status, plain, err = run()
        print("ARM stdout (pipe):\n" + plain, flush=True)
        assert (status, err) == (0, ""), (status, err, plain)
        assert "pifetch" not in plain and "\x1b" not in plain
        assert "Kernel: PiOS " in plain and "Host: Unicorn (emu)" in plain
        assert "CPU: ARM926" in plain and "Uptime: 1h 2m " in plain
        ram = re.search(r"RAM: (\d+) / (\d+) KiB", plain)
        assert ram and 0 < int(ram[1]) <= int(ram[2])
        assert "SD card: 16 MiB" in plain and re.search(r"Packages: [1-9]\d*", plain)
        assert "Link:" in plain and "Battery:" not in plain and "swap:" not in plain
        for width in (12, 26, 52, 80):
            status, pretty, err = run(f"--logo --width {width}")
            assert (status, err) == (0, "") and "\x1b" not in pretty
            assert max(map(len, pretty.splitlines())) <= width, (width, pretty)
            assert ("=======" in pretty) == (width >= 20), (width, pretty)
            if width == 26:
                assert "Unicorn (emu)" in pretty
                print("ARM 26 cols:\n" + pretty, flush=True)
            if width == 80:
                assert any("Kernel" in row and ".'___" in row for row in pretty.splitlines()) or any(
                    "Kernel" in row and "/ /" in row for row in pretty.splitlines())
                print("ARM 80 cols:\n" + pretty, flush=True)
        assert run("--version") == (0, "pifetch 1.0.0\n", "")
        assert run("--width 3")[0] == 2 and run("--not-an-option")[0] == 2
        # Exercise the local physical-keypad console in the emulator, not just
        # the width override on a pipe. Use its actual 10x26 output and prompt.
        for ch in "/sd/pifetch.elf":
            v.events.append(256 + ord(ch))
            step()
        v.events.append(13); step()
        v.events.append(-13); step()
        for _ in range(32):
            step()
        v.call("refresh")
        rows = [r[2] for r in v.lines]
        assert any("RAM:" in r for r in rows) and any("Unicorn (emu)" in r for r in rows), rows
        assert not any("\x1b" in r for r in rows), rows
        print("ARM local TTY (actual LCD rows):\n" + "\n".join(rows), flush=True)
    finally:
        v.call("free", mem)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        card = Path(temp) / "card.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True, capture_output=True)
        with PyFatFS(str(card)) as fs:
            fs.writebytes("/pifetch.elf", Path("build/pifetch.elf").read_bytes())
        vita = Vita(card, auto_tmp=True, block_clock=True)
        try:
            check(vita)
        finally:
            vita.close()
