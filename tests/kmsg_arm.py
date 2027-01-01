"""dmesg --all joins both kernel.log generations with lines still in RAM."""
import os, re, subprocess, sys, tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from tty_wire import foreground_id

with tempfile.TemporaryDirectory(dir="build") as td:
    card = Path(td) / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True, capture_output=True)
    v = Vita(card, auto_tmp=True, block_clock=True, build=os.environ["PIOS_ARM_BUILD"])
    try:
        tty = v.call("tty_vt_prepare", 0)

        def text(fn, line, *args):
            v.cpu.mem_write(v.buffer, line.encode() + b"\0")
            dst = v.buffer + 256
            v.cpu.mem_write(dst, bytes(208))
            v.call(fn, tty, v.buffer, *args, dst)
            return bytes(v.cpu.mem_read(dst, 208)).split(b"\0", 1)[0]

        def cmd(line):
            r = text("shell_service", line)
            ticket = foreground_id(r.decode(errors="replace"))
            out = bytearray()
            for _ in range(4000):
                if not ticket:
                    return r
                r = text("tty_foreground", ticket, 0)
                if r.startswith(b"pending\n\x1elog "):
                    out += r[13:]
                elif r.startswith(b"done\n"):
                    return bytes(out + r[5:])
            raise AssertionError((line, r, out[-200:]))

        def emit(first, last):
            for n in range(first, last):
                v.cpu.mem_write(v.buffer, f"{n} test kmsg OK\0".encode())
                v.call("log_commit", v.buffer)

        def rows(out):
            return [int(n) for n in re.findall(rb"^(\d+) test kmsg OK\r?$", out, re.M)]

        assert cmd("echo ready") == b"ready"
        emit(0, 5)
        assert rows(cmd("dmesg --all")) == list(range(5)), "no file: RAM only"
        v.call("kmsg_init", 0)
        assert b"--- boot, kernel" in cmd("cat /var/log/kernel.log")
        for n in range(5, 205, 40):
            emit(n, n + 40)
            v.call("kmsg_flush")
        emit(205, 215)
        out = cmd("dmesg --all")
        assert rows(out) == list(range(215)), rows(out)
        assert rows(cmd("dmesg"))[-1] == 214 and len(rows(cmd("dmesg"))) <= 64
        assert cmd("mv /var/log/kernel.log /var/log/kernel.log.1") == b""
        v.call("kmsg_flush")
        emit(215, 220)
        assert rows(cmd("dmesg --all")) == list(range(220))
        print("PASS ARM dmesg --all: RAM only, file plus RAM, both generations")
    finally:
        v.close()
